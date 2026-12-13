//! Cross-validation and RNF-3 limit enforcement for v2 audio packs (T-1.08, T-1.09).

use super::types::{
    AudioPack, AudioPackError, CorrespondencePoint, MAX_ALTERNATIVES_PER_ENTRY,
    MAX_CONDITIONS_PER_SEQUENCE, MAX_CORRESPONDENCE_POINTS, MAX_EFFECTS_LANE_LIMIT,
    MAX_ENTRIES_PER_PACK, MAX_NOTE_VARIANTS_PER_NOTE, MAX_NOTES_PER_PACK, MAX_NOTES_PER_SCORE,
    MAX_PARTS_PER_PIECE, MAX_SEGMENTS_PER_SCORE, MAX_TEMPO_VARIANTS_PER_SEQUENCE,
    MAX_TRAVERSALS_PER_SCORE, Score, UNKNOWN_END_TICK,
};
use std::collections::HashMap;

fn check_limit(actual: usize, max: usize, limit_name: &str) -> Result<(), AudioPackError> {
    if actual > max {
        return Err(AudioPackError::new(
            "LIMIT_EXCEEDED",
            format!("{limit_name} ({actual}) exceeds maximum {max}"),
        ));
    }
    Ok(())
}

fn score_max_tick(score: &Score) -> u64 {
    let mut max_t = 0u64;
    for note in &score.notes {
        max_t = max_t.max(note.start_tick);
        if note.end_tick != UNKNOWN_END_TICK {
            max_t = max_t.max(note.end_tick);
        }
    }
    for seg in &score.segments {
        max_t = max_t.max(seg.end_tick);
    }
    max_t
}

fn validate_correspondence_points(
    seq_id: &str,
    asset_path: &str,
    pts: &[CorrespondencePoint],
    max_score_tick: u64,
    asset_len: Option<u64>,
) -> Result<(), AudioPackError> {
    for (i, pt) in pts.iter().enumerate() {
        if pt.score_tick > max_score_tick {
            return Err(AudioPackError::new(
                "CROSS_INVALID_CORRESPONDENCE",
                format!(
                    "sequence '{seq_id}' correspondence point {i} score_tick {} exceeds score end {}",
                    pt.score_tick, max_score_tick
                ),
            ));
        }
        if let Some(len) = asset_len
            && pt.hd_sample_pos > len
        {
            return Err(AudioPackError::new(
                "CROSS_HD_POS_OUT_OF_RANGE",
                format!(
                    "sequence '{seq_id}' asset '{asset_path}' sample position {} exceeds file length {len}",
                    pt.hd_sample_pos
                ),
            ));
        }
        if i > 0 {
            let prev = pts[i - 1];
            if pt.score_tick <= prev.score_tick || pt.hd_sample_pos <= prev.hd_sample_pos {
                return Err(AudioPackError::new(
                    "CROSS_INVALID_CORRESPONDENCE",
                    format!(
                        "sequence '{seq_id}' correspondence point {i} is not strictly increasing"
                    ),
                ));
            }
        }
    }
    Ok(())
}

fn validate_conditions(
    owner_kind: &str,
    owner_id: &str,
    conditions: &[super::Condition],
) -> Result<(), AudioPackError> {
    for cond in conditions {
        let expr = cond.expression.trim();
        if expr.is_empty()
            || expr.contains(">>>")
            || expr.contains("<<<")
            || expr.matches('(').count() != expr.matches(')').count()
        {
            return Err(AudioPackError::new(
                "INVALID_CONDITION",
                format!(
                    "{owner_kind} '{owner_id}' has malformed condition '{}'",
                    cond.expression
                ),
            ));
        }
        if cond.weight == 0 || cond.weight > 8 {
            return Err(AudioPackError::new(
                "INVALID_CONDITION_WEIGHT",
                format!(
                    "{owner_kind} '{owner_id}' condition '{}' has weight {} outside 1..=8",
                    cond.expression, cond.weight
                ),
            ));
        }
    }
    Ok(())
}

/// Validates RNF-3 limits and cross-references across `pack` (RF-2.1, RF-2.3, RF-2.5, RF-14.4).
pub fn validate_pack(
    pack: &AudioPack,
    asset_sample_lengths: Option<&HashMap<String, u64>>,
) -> Result<(), AudioPackError> {
    let cat = &pack.catalog;

    // 1. Pack-level RNF-3 limits.
    let total_entries = cat.piece.len() + cat.sequence.len() + cat.unreplaced_score.len();
    check_limit(
        total_entries,
        MAX_ENTRIES_PER_PACK,
        "total_pieces_sequences_unreplaced",
    )?;
    if cat.lanes.effects.max_simultaneous == 0 {
        return Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            "effects_max_simultaneous must be >= 1",
        ));
    }
    check_limit(
        usize::from(cat.lanes.effects.max_simultaneous),
        usize::from(MAX_EFFECTS_LANE_LIMIT),
        "effects_max_simultaneous",
    )?;

    let mut total_notes = 0usize;
    let mut scores_by_id: HashMap<&str, &Score> = HashMap::with_capacity(pack.scores.len());
    for score in &pack.scores {
        check_limit(score.notes.len(), MAX_NOTES_PER_SCORE, "notes_per_score")?;
        total_notes = total_notes.saturating_add(score.notes.len());
        check_limit(total_notes, MAX_NOTES_PER_PACK, "notes_per_pack")?;
        check_limit(
            score.segments.len(),
            MAX_SEGMENTS_PER_SCORE,
            "segments_per_score",
        )?;
        check_limit(
            score.traversals.len(),
            MAX_TRAVERSALS_PER_SCORE,
            "traversals_per_score",
        )?;

        let mut prev_start = 0u64;
        for (idx, note) in score.notes.iter().enumerate() {
            check_limit(
                note.variants.len(),
                MAX_NOTE_VARIANTS_PER_NOTE,
                "note_variants_per_position",
            )?;
            if idx > 0 && note.start_tick < prev_start {
                return Err(AudioPackError::new(
                    "CROSS_UNORDERED_NOTES",
                    format!(
                        "score '{}' note {idx} start_tick {} precedes previous start_tick {prev_start}",
                        score.id, note.start_tick
                    ),
                ));
            }
            prev_start = note.start_tick;
        }
        scores_by_id.insert(score.id.as_str(), score);
    }

    // 2. Pieces: score presence, parts/alternatives limits.
    for piece in &cat.piece {
        check_limit(piece.parts.len(), MAX_PARTS_PER_PIECE, "parts_per_piece")?;
        check_limit(
            piece.alternatives.len(),
            MAX_ALTERNATIVES_PER_ENTRY,
            "alternatives_per_piece",
        )?;
        let Some(score) = scores_by_id.get(piece.score_id.as_str()) else {
            return Err(AudioPackError::new(
                "CROSS_MISSING_SCORE",
                format!(
                    "piece '{}' references missing score '{}'",
                    piece.id, piece.score_id
                ),
            ));
        };
        if score.notes.is_empty() {
            return Err(AudioPackError::new(
                "CROSS_MISSING_SCORE",
                format!(
                    "piece '{}' score '{}' has no notes",
                    piece.id, piece.score_id
                ),
            ));
        }
        for alt in &piece.alternatives {
            validate_conditions("piece", &piece.id, &alt.conditions)?;
        }
    }

    // 3. Unreplaced scores: score presence.
    for unrep in &cat.unreplaced_score {
        let Some(score) = scores_by_id.get(unrep.score_id.as_str()) else {
            return Err(AudioPackError::new(
                "CROSS_MISSING_SCORE",
                format!(
                    "unreplaced_score '{}' references missing score '{}'",
                    unrep.id, unrep.score_id
                ),
            ));
        };
        if score.notes.is_empty() {
            return Err(AudioPackError::new(
                "CROSS_MISSING_SCORE",
                format!(
                    "unreplaced_score '{}' score '{}' has no notes",
                    unrep.id, unrep.score_id
                ),
            ));
        }
    }

    // 4. Sequences: score presence, correspondence points, HD bounds, tempo variants.
    let mut seqs_by_piece: HashMap<&str, Vec<&super::types::Sequence>> = HashMap::new();
    for seq in &cat.sequence {
        check_limit(
            seq.conditions.len(),
            MAX_CONDITIONS_PER_SEQUENCE,
            "conditions_per_sequence",
        )?;
        validate_conditions("sequence", &seq.id, &seq.conditions)?;
        check_limit(
            seq.correspondence_points.len(),
            MAX_CORRESPONDENCE_POINTS,
            "correspondence_points_per_sequence",
        )?;
        check_limit(
            seq.tempo_variants.len(),
            MAX_TEMPO_VARIANTS_PER_SEQUENCE,
            "tempo_variants_per_sequence",
        )?;

        let Some(score) = scores_by_id.get(seq.score_id.as_str()) else {
            return Err(AudioPackError::new(
                "CROSS_MISSING_SCORE",
                format!(
                    "sequence '{}' references missing score '{}'",
                    seq.id, seq.score_id
                ),
            ));
        };
        if score.notes.is_empty() {
            return Err(AudioPackError::new(
                "CROSS_MISSING_SCORE",
                format!(
                    "sequence '{}' score '{}' has no notes",
                    seq.id, seq.score_id
                ),
            ));
        }

        let max_tick = score_max_tick(score);
        let asset_len = asset_sample_lengths.and_then(|m| m.get(&seq.hd_asset_path).copied());
        if let Some(len) = asset_len
            && seq.entry_point_samples > len
        {
            return Err(AudioPackError::new(
                "CROSS_HD_POS_OUT_OF_RANGE",
                format!(
                    "sequence '{}' asset '{}' entry_point_samples {} exceeds file length {len}",
                    seq.id, seq.hd_asset_path, seq.entry_point_samples
                ),
            ));
        }
        validate_correspondence_points(
            &seq.id,
            &seq.hd_asset_path,
            &seq.correspondence_points,
            max_tick,
            asset_len,
        )?;

        for (vi, tv) in seq.tempo_variants.iter().enumerate() {
            check_limit(
                tv.correspondence_points.len(),
                MAX_CORRESPONDENCE_POINTS,
                "correspondence_points_per_tempo_variant",
            )?;
            if tv.ratio_num == 0 || tv.ratio_den == 0 {
                return Err(AudioPackError::new(
                    "CROSS_TEMPO_VARIANT_INVALID",
                    format!(
                        "sequence '{}' tempo variant '{}' has zero ratio",
                        seq.id, tv.id
                    ),
                ));
            }
            // Must differ from 1.0 by >= 0.5% (|num - den| * 200 >= den).
            let diff_from_one = u128::from(tv.ratio_num.abs_diff(tv.ratio_den));
            if diff_from_one * 200 < u128::from(tv.ratio_den) {
                return Err(AudioPackError::new(
                    "CROSS_TEMPO_VARIANT_INVALID",
                    format!(
                        "sequence '{}' tempo variant '{}' ratio {}/{} is within 0.5% of 1.0",
                        seq.id, tv.id, tv.ratio_num, tv.ratio_den
                    ),
                ));
            }
            // Must differ from every other variant by >= 1.0% (D-18).
            for other in seq.tempo_variants.iter().skip(vi + 1) {
                let lhs = u128::from(tv.ratio_num) * u128::from(other.ratio_den);
                let rhs = u128::from(other.ratio_num) * u128::from(tv.ratio_den);
                let denom = u128::from(tv.ratio_den) * u128::from(other.ratio_den);
                if lhs.abs_diff(rhs) * 100 < denom {
                    return Err(AudioPackError::new(
                        "CROSS_TEMPO_VARIANT_INVALID",
                        format!(
                            "sequence '{}' tempo variants '{}' and '{}' differ by less than 1%",
                            seq.id, tv.id, other.id
                        ),
                    ));
                }
            }
            let tv_len = asset_sample_lengths.and_then(|m| m.get(&tv.hd_asset_path).copied());
            validate_correspondence_points(
                &seq.id,
                &tv.hd_asset_path,
                &tv.correspondence_points,
                max_tick,
                tv_len,
            )?;
        }

        if let Some(pid) = &seq.piece_id {
            seqs_by_piece.entry(pid.as_str()).or_default().push(seq);
        }
    }

    validate_part_links(cat)?;

    // 5. Multi-part piece coherence (RF-2.4, RF-2.5).
    for piece in &cat.piece {
        if piece.parts.len() <= 1 {
            continue;
        }
        let Some(parts_seqs) = seqs_by_piece.get(piece.id.as_str()) else {
            continue;
        };
        if let Some((first, rest)) = parts_seqs.split_first() {
            let expected_ratios: Vec<(u32, u32)> = first
                .tempo_variants
                .iter()
                .map(|v| (v.ratio_num, v.ratio_den))
                .collect();
            for seq in rest {
                if seq.no_variant != first.no_variant {
                    return Err(AudioPackError::new(
                        "CROSS_PART_POLICY_MISMATCH",
                        format!("piece '{}' parts disagree on no_variant policy", piece.id),
                    ));
                }
                let ratios: Vec<(u32, u32)> = seq
                    .tempo_variants
                    .iter()
                    .map(|v| (v.ratio_num, v.ratio_den))
                    .collect();
                if ratios != expected_ratios {
                    return Err(AudioPackError::new(
                        "CROSS_PART_POLICY_MISMATCH",
                        format!("piece '{}' parts disagree on tempo_variants", piece.id),
                    ));
                }
            }
        }
    }

    Ok(())
}

fn part_link_error(message: String) -> AudioPackError {
    AudioPackError::new("CROSS_PART_LINK_INVALID", message)
}

/// Each Sequence of a piece names the part it plays (`part_id`). The link is
/// required when the piece has more than one part; a part is played by at
/// most one Sequence. Sequences that a piece alternative targets are exempt
/// from both rules, since they stand in for another Sequence of the piece.
fn validate_part_links(cat: &super::types::AudioCatalog) -> Result<(), AudioPackError> {
    let pieces: HashMap<&str, &super::types::Piece> =
        cat.piece.iter().map(|p| (p.id.as_str(), p)).collect();
    let mut taken: HashMap<(&str, u32), &str> = HashMap::new();
    for seq in &cat.sequence {
        let Some(pid) = seq.piece_id.as_deref() else {
            if let Some(part) = seq.part_id {
                return Err(part_link_error(format!(
                    "sequence '{}' declares part_id {part} without piece_id",
                    seq.id
                )));
            }
            continue;
        };
        let Some(piece) = pieces.get(pid) else {
            return Err(part_link_error(format!(
                "sequence '{}' references unknown piece '{pid}'",
                seq.id
            )));
        };
        let alternative = piece.alternatives.iter().any(|a| a.sequence_id == seq.id);
        let part = match seq.part_id {
            Some(part) if !piece.parts.iter().any(|p| p.id == part) => {
                return Err(part_link_error(format!(
                    "sequence '{}' references part {part}, which piece '{pid}' does not declare",
                    seq.id
                )));
            }
            Some(part) => Some(part),
            None if piece.parts.len() > 1 && !alternative => {
                return Err(part_link_error(format!(
                    "sequence '{}' must declare part_id: piece '{pid}' has {} parts",
                    seq.id,
                    piece.parts.len()
                )));
            }
            // With a single part, the Sequence plays it.
            None => (piece.parts.len() == 1).then(|| piece.parts[0].id),
        };
        if let (Some(part), false) = (part, alternative)
            && let Some(other) = taken.insert((pid, part), seq.id.as_str())
        {
            return Err(part_link_error(format!(
                "sequences '{other}' and '{}' both play part {part} of piece '{pid}'",
                seq.id
            )));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::audio_pack::rnf3_fixture::build_rnf3_max_pack;
    use crate::audio_pack::types::*;

    fn minimal_valid_pack() -> AudioPack {
        AudioPack {
            catalog: AudioCatalog {
                format: FormatHeader {
                    version_major: 2,
                    version_minor: 0,
                    fingerprint_contract: "ayther-fp-v1".to_owned(),
                    content_identity: "v1".to_owned(),
                },
                lanes: LanesConfig::default(),
                piece: vec![Piece {
                    id: "p1".to_owned(),
                    lane: LaneKind::MainMusic,
                    score_id: "s1".to_owned(),
                    parts: vec![Part {
                        id: 1,
                        name: "lead".to_owned(),
                        fixed: true,
                        independent: false,
                    }],
                    priority: 0,
                    crossfade_ms: 50,
                    no_variant: NoVariantPolicy::HdUnsynced,
                    alternatives: vec![],
                }],
                sequence: vec![Sequence {
                    id: "seq1".to_owned(),
                    piece_id: Some("p1".to_owned()),
                    part_id: None,
                    score_id: "s1".to_owned(),
                    hd_asset_path: "audio/p1.ogg".to_owned(),
                    fixed: true,
                    independent: false,
                    entry_point_samples: 0,
                    fade_in_ms: 0,
                    fade_out_ms: 100,
                    volume_eighth_db: 0,
                    no_variant: NoVariantPolicy::HdUnsynced,
                    conditions: vec![],
                    correspondence_points: vec![
                        CorrespondencePoint {
                            score_tick: 0,
                            hd_sample_pos: 0,
                        },
                        CorrespondencePoint {
                            score_tick: 100,
                            hd_sample_pos: 44100,
                        },
                    ],
                    tempo_variants: vec![],
                }],
                unreplaced_score: vec![],
                soundfont: vec![],
            },
            scores: vec![Score {
                id: "s1".to_owned(),
                capture_fps_num: 60,
                capture_fps_den: 1,
                notes: vec![ScoreNote {
                    signature: 1,
                    instrument: 1,
                    chip: 0,
                    channel: 0,
                    channel_type: ChannelType::Fm,
                    match_rule: MatchRule::Exact,
                    pitch: 60,
                    intensity_eighth_db: 0,
                    start_tick: 0,
                    end_tick: 100,
                    part_id: 1,
                    intensity_changes: vec![],
                    variants: vec![],
                }],
                segments: vec![],
                traversals: vec![],
                loop_region: None,
            }],
        }
    }

    /// T-FMT-6: rejects missing score, unordered notes, bad correspondence, HD out of range,
    /// invalid tempo variants, and part policy mismatch.
    #[test]
    fn t_fmt_6_cross_validation_rejects_incoherences() {
        let mut bounds = HashMap::new();
        bounds.insert("audio/p1.ogg".to_owned(), 100_000u64);
        validate_pack(&minimal_valid_pack(), Some(&bounds)).expect("baseline valid");

        // 1. Missing score.
        let mut missing_score = minimal_valid_pack();
        missing_score.scores.clear();
        assert_eq!(
            validate_pack(&missing_score, None).unwrap_err().code,
            "CROSS_MISSING_SCORE"
        );

        // 2. Unordered notes.
        let mut unordered = minimal_valid_pack();
        let mut n2 = unordered.scores[0].notes[0].clone();
        n2.start_tick = 10;
        let mut n3 = n2.clone();
        n3.start_tick = 5;
        unordered.scores[0].notes.push(n2);
        unordered.scores[0].notes.push(n3);
        assert_eq!(
            validate_pack(&unordered, None).unwrap_err().code,
            "CROSS_UNORDERED_NOTES"
        );

        // 3. Correspondence out of score bounds.
        let mut bad_corr = minimal_valid_pack();
        bad_corr.catalog.sequence[0].correspondence_points[1].score_tick = 500;
        assert_eq!(
            validate_pack(&bad_corr, None).unwrap_err().code,
            "CROSS_INVALID_CORRESPONDENCE"
        );

        // 4. HD sample position out of asset bounds.
        let mut bad_hd = minimal_valid_pack();
        bad_hd.catalog.sequence[0].correspondence_points[1].hd_sample_pos = 200_000;
        assert_eq!(
            validate_pack(&bad_hd, Some(&bounds)).unwrap_err().code,
            "CROSS_HD_POS_OUT_OF_RANGE"
        );

        // 5. Tempo variant too close to 1.0 (< 0.5%).
        let mut bad_tv = minimal_valid_pack();
        bad_tv.catalog.sequence[0]
            .tempo_variants
            .push(TempoVariant {
                id: "tiny".to_owned(),
                hd_asset_path: "audio/p1.ogg".to_owned(),
                ratio_num: 1001,
                ratio_den: 1000,
                correspondence_points: vec![],
            });
        assert_eq!(
            validate_pack(&bad_tv, None).unwrap_err().code,
            "CROSS_TEMPO_VARIANT_INVALID"
        );

        // 6. Multi-part piece policy mismatch.
        let mut mismatch = minimal_valid_pack();
        mismatch.catalog.piece[0].parts.push(Part {
            id: 2,
            name: "drums".to_owned(),
            fixed: false,
            independent: false,
        });
        mismatch.catalog.sequence[0].part_id = Some(1);
        let mut seq2 = mismatch.catalog.sequence[0].clone();
        seq2.id = "seq2".to_owned();
        seq2.part_id = Some(2);
        seq2.no_variant = NoVariantPolicy::Original;
        mismatch.catalog.sequence.push(seq2);
        assert_eq!(
            validate_pack(&mismatch, None).unwrap_err().code,
            "CROSS_PART_POLICY_MISMATCH"
        );
    }

    /// Spec 015: each Sequence of a piece names the part it plays.
    #[test]
    fn part_links_are_required_valid_and_unique() {
        let code = |pack: &AudioPack| validate_pack(pack, None).map_err(|e| e.code);
        let link: Result<(), &str> = Err("CROSS_PART_LINK_INVALID");

        // A single-part piece accepts a Sequence with or without part_id.
        let single = minimal_valid_pack();
        assert_eq!(code(&single), Ok(()));
        let mut explicit = minimal_valid_pack();
        explicit.catalog.sequence[0].part_id = Some(1);
        assert_eq!(code(&explicit), Ok(()));

        // Two parts: both Sequences named, each with its own part.
        let two_parts = || {
            let mut p = minimal_valid_pack();
            p.catalog.piece[0].parts.push(Part {
                id: 2,
                name: "drums".to_owned(),
                fixed: true,
                independent: false,
            });
            p.catalog.sequence[0].part_id = Some(1);
            let mut seq2 = p.catalog.sequence[0].clone();
            seq2.id = "seq2".to_owned();
            seq2.part_id = Some(2);
            p.catalog.sequence.push(seq2);
            p
        };
        assert_eq!(code(&two_parts()), Ok(()));

        let mut missing = two_parts();
        missing.catalog.sequence[1].part_id = None;
        assert_eq!(code(&missing), link);

        let mut undeclared = two_parts();
        undeclared.catalog.sequence[1].part_id = Some(7);
        assert_eq!(code(&undeclared), link);

        let mut repeated = two_parts();
        repeated.catalog.sequence[1].part_id = Some(1);
        assert_eq!(code(&repeated), link);

        let mut repeated_single = minimal_valid_pack();
        let mut other = repeated_single.catalog.sequence[0].clone();
        other.id = "seq_other".to_owned();
        repeated_single.catalog.sequence.push(other);
        assert_eq!(code(&repeated_single), link);

        let mut without_piece = minimal_valid_pack();
        without_piece.catalog.sequence[0].piece_id = None;
        without_piece.catalog.sequence[0].part_id = Some(1);
        assert_eq!(code(&without_piece), link);

        let mut unknown_piece = minimal_valid_pack();
        unknown_piece.catalog.sequence[0].piece_id = Some("nope".to_owned());
        assert_eq!(code(&unknown_piece), link);

        // An alternative stands in for a part: it may repeat the part or omit it.
        let mut alt = two_parts();
        let mut alt_seq = alt.catalog.sequence[0].clone();
        alt_seq.id = "seq_alt".to_owned();
        alt.catalog.sequence.push(alt_seq.clone());
        alt.catalog.piece[0].alternatives.push(Alternative {
            id: "alt".to_owned(),
            sequence_id: "seq_alt".to_owned(),
            conditions: vec![],
        });
        assert_eq!(code(&alt), Ok(()));
        alt.catalog.sequence[2].part_id = None;
        assert_eq!(code(&alt), Ok(()));
        alt.catalog.sequence[2].part_id = Some(9);
        assert_eq!(code(&alt), link);
    }

    /// T-FMT-7: RNF-3 pack limits accepted at max and rejected at max + 1 naming the limit.
    #[test]
    fn t_fmt_7_rnf3_limits_at_max_and_max_plus_one() {
        let max_pack = build_rnf3_max_pack();
        validate_pack(&max_pack, None).expect("pack at RNF-3 maximums must be accepted");

        // Exceed total entries (4096 + 1).
        let mut over_entries = minimal_valid_pack();
        for i in 0..MAX_ENTRIES_PER_PACK {
            over_entries.catalog.unreplaced_score.push(UnreplacedScore {
                id: format!("u_{i}"),
                score_id: "s1".to_owned(),
                lane: LaneKind::MainMusic,
            });
        }
        let err = validate_pack(&over_entries, None).unwrap_err();
        assert_eq!(err.code, "LIMIT_EXCEEDED");
        assert!(err.message.contains("total_pieces_sequences_unreplaced"));

        // Exceed notes per score (65536 + 1).
        let mut over_notes = minimal_valid_pack();
        let base_note = over_notes.scores[0].notes[0].clone();
        over_notes.scores[0]
            .notes
            .resize(MAX_NOTES_PER_SCORE + 1, base_note);
        let err = validate_pack(&over_notes, None).unwrap_err();
        assert_eq!(err.code, "LIMIT_EXCEEDED");
        assert!(err.message.contains("notes_per_score"));

        // Exceed parts per piece (32 + 1).
        let mut over_parts = minimal_valid_pack();
        for i in 2..=(MAX_PARTS_PER_PIECE + 1) {
            over_parts.catalog.piece[0].parts.push(Part {
                id: i as u32,
                name: format!("p_{i}"),
                fixed: true,
                independent: false,
            });
        }
        let err = validate_pack(&over_parts, None).unwrap_err();
        assert_eq!(err.code, "LIMIT_EXCEEDED");
        assert!(err.message.contains("parts_per_piece"));

        // Exceed effects max_simultaneous (33).
        let mut over_fx = minimal_valid_pack();
        over_fx.catalog.lanes.effects.max_simultaneous = MAX_EFFECTS_LANE_LIMIT + 1;
        let err = validate_pack(&over_fx, None).unwrap_err();
        assert_eq!(err.code, "LIMIT_EXCEEDED");
        assert!(err.message.contains("effects_max_simultaneous"));
    }

    #[test]
    fn validate_additional_types_l10n_and_cross_checks() {
        use crate::audio_pack::l10n::{PackLocale, localized_pack_message};

        // Cover types.rs Display & from_u8
        let err = AudioPackError::new("TEST_CODE", "msg");
        assert_eq!(format!("{err}"), "TEST_CODE: msg");
        assert_eq!(MatchRule::from_u8(2), Some(MatchRule::InstrumentOnly));
        assert_eq!(MatchRule::from_u8(99), None);
        assert_eq!(ChannelType::from_u8(1), Some(ChannelType::Dac));
        assert_eq!(ChannelType::from_u8(2), Some(ChannelType::PsgTone));
        assert_eq!(ChannelType::from_u8(3), Some(ChannelType::PsgNoise));
        assert_eq!(ChannelType::from_u8(4), Some(ChannelType::Pcm));
        assert_eq!(ChannelType::from_u8(99), None);

        // Cover l10n.rs PackLocale::from_tag & fallback message
        assert_eq!(PackLocale::from_tag("es-ES"), PackLocale::Es);
        assert_eq!(PackLocale::from_tag("fr"), PackLocale::En);
        assert!(!localized_pack_message("UNKNOWN_CODE", PackLocale::En).is_empty());
        assert!(!localized_pack_message("UNKNOWN_CODE", PackLocale::Es).is_empty());
    }
}
