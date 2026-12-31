//! Audio pack v2 format types, binary score reader/writer, and catalog serializer.

pub mod builder;
pub mod catalog;
pub mod crc32c;
pub mod ffi;
pub mod l10n;
pub mod rnf3_fixture;
pub mod scores_bin;
pub mod types;
pub mod validate;
pub mod writer;

pub use catalog::{
    CatalogParseOutcome, ENGINE_FINGERPRINT_CONTRACT, open_catalog_with_legacy_check,
    parse_catalog_strict,
};
pub use l10n::{ALL_PACK_ERROR_CODES, PackLocale, localized_pack_message};
pub use scores_bin::{read_scores_bin, write_scores_bin};
pub use types::*;
pub use validate::validate_pack;
pub use writer::{
    SerializedAudioPack, read_audio_pack, read_catalog_toml, write_audio_pack, write_catalog_toml,
};

#[cfg(test)]
mod tests {
    use super::*;

    /// T-1.07: a pack written and read back is identical field by field.
    #[test]
    fn t_1_07_roundtrip_pack_identical_field_by_field() {
        let pack = AudioPack {
            catalog: AudioCatalog {
                format: FormatHeader {
                    version_major: AUDIO_PACK_FORMAT_MAJOR,
                    version_minor: AUDIO_PACK_FORMAT_MINOR,
                    fingerprint_contract: "ayther-fp-v1".to_owned(),
                    content_identity: "roundtrip-001".to_owned(),
                },
                lanes: LanesConfig {
                    effects: EffectsLaneConfig {
                        max_simultaneous: 12,
                    },
                },
                piece: vec![Piece {
                    id: "piece_boss".to_owned(),
                    lane: LaneKind::MainMusic,
                    score_id: "score_boss".to_owned(),
                    parts: vec![
                        Part {
                            id: 1,
                            name: "Strings".to_owned(),
                            fixed: true,
                            independent: false,
                        },
                        Part {
                            id: 2,
                            name: "Drums".to_owned(),
                            fixed: false,
                            independent: false,
                        },
                    ],
                    priority: 20,
                    crossfade_ms: 50,
                    no_variant: NoVariantPolicy::Original,
                    alternatives: vec![Alternative {
                        id: "alt_low_hp".to_owned(),
                        sequence_id: "seq_boss_low_hp".to_owned(),
                        conditions: vec![Condition {
                            expression: "mem.u8(0x1000) < 10".to_owned(),
                            weight: 4,
                        }],
                    }],
                }],
                sequence: vec![Sequence {
                    id: "seq_boss".to_owned(),
                    piece_id: Some("piece_boss".to_owned()),
                    part_id: Some(1),
                    score_id: "score_boss".to_owned(),
                    hd_asset_path: "audio/hd/boss.ogg".to_owned(),
                    fixed: true,
                    independent: false,
                    entry_point_samples: 4410,
                    fade_in_ms: 10,
                    fade_out_ms: 100,
                    volume_eighth_db: -4,
                    no_variant: NoVariantPolicy::Original,
                    conditions: vec![Condition {
                        expression: "mem.u8(0x2000) == 1".to_owned(),
                        weight: 2,
                    }],
                    correspondence_points: vec![
                        CorrespondencePoint {
                            score_tick: 0,
                            hd_sample_pos: 0,
                        },
                        CorrespondencePoint {
                            score_tick: 120,
                            hd_sample_pos: 88200,
                        },
                    ],
                    tempo_variants: vec![TempoVariant {
                        id: "pal_50hz".to_owned(),
                        hd_asset_path: "audio/hd/boss_pal.ogg".to_owned(),
                        ratio_num: 5,
                        ratio_den: 6,
                        correspondence_points: vec![CorrespondencePoint {
                            score_tick: 0,
                            hd_sample_pos: 0,
                        }],
                    }],
                }],
                soundfont: vec![SoundFontAssignment {
                    id: "sf_bass".to_owned(),
                    instrument_hash: 0xDEAD_BEEF_CAFE_0001,
                    bank: 0,
                    preset: 33,
                    gain_eighth_db: 8,
                    lane: LaneKind::MainMusic,
                }],
                ext: CatalogExtensions {
                    order: Some(OrderExtension {
                        required: false,
                        piece: vec![PieceOrder {
                            id: "piece_boss".to_owned(),
                            lanes: vec![OrderLane {
                                sequences: vec!["seq_boss".to_owned()],
                                repeat: Some([0, 0]),
                            }],
                        }],
                    }),
                },
            },
            scores: vec![Score {
                id: "score_boss".to_owned(),
                capture_fps_num: 60,
                capture_fps_den: 1,
                notes: vec![ScoreNote {
                    signature: 0x1001,
                    instrument: 0xA001,
                    chip: 0,
                    channel: 0,
                    channel_type: ChannelType::Fm,
                    match_rule: MatchRule::Exact,
                    pitch: 60,
                    intensity_eighth_db: -8,
                    start_tick: 0,
                    end_tick: 120,
                    part_id: 1,
                    intensity_changes: vec![],
                    variants: vec![],
                }],
                segments: vec![ScoreSegment {
                    id: 1,
                    name: "Main".to_owned(),
                    start_tick: 0,
                    end_tick: 120,
                }],
                traversals: vec![ScoreTraversal {
                    id: 1,
                    segment_ids: vec![1],
                }],
                loop_region: Some(ScoreLoop {
                    entry_segment_id: 1,
                    loop_start_segment_id: 1,
                    loop_end_segment_id: 1,
                }),
            }],
        };

        let serialized = write_audio_pack(&pack).expect("write_audio_pack should succeed");
        let roundtripped = read_audio_pack(&serialized.catalog_toml, &serialized.scores_bin)
            .expect("read_audio_pack should succeed");
        assert_eq!(roundtripped, pack);
    }
}
