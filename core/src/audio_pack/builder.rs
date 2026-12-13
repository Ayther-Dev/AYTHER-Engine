//! Writing the v2 audio pack through the C ABI (spec 015 RF-2, DT-2, E-1) and
//! building a score from note events (spec 015 RF-4.13, DT-5, E-2).
//!
//! The builder holds an [`AudioPack`] described field by field and serializes it
//! with [`write_audio_pack`]. Before handing out any byte it reads the result back
//! through the same path as [`super::ffi::ayther_audio_pack_open`]: a pack the
//! builder writes is, by construction, one the Engine accepts, and a pack it
//! rejects fails with the same code the reader would give (RF-2.1).

use super::catalog::{ENGINE_FINGERPRINT_CONTRACT, open_catalog_with_legacy_check};
use super::ffi::{
    AytherAudioPackNoteInfo, AytherAudioPackNoteVariantInfo, AytherAudioPackPartInfo,
    AytherAudioPackPieceInfo, AytherAudioPackScoreInfo, AytherAudioPackSegmentInfo,
    AytherAudioPackSequenceInfo,
};
use super::l10n::{PackLocale, localized_pack_message};
use super::scores_bin::{read_scores_bin, write_scores_bin};
use super::types::*;
use super::validate::validate_pack;
use super::writer::write_catalog_toml;
use crate::audio_event::{CHIP_FM, CHIP_PSG, NO_PITCH};
use crate::audio_stream_v2::{
    AudioNoteEventV2, NOTE_EVENT_V2_CHANGE, NOTE_EVENT_V2_OFF, NOTE_EVENT_V2_ON,
};

use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::ffi::{CStr, CString};
use std::os::raw::c_char;
use std::path::Path;

/// Chip id of the Sega CD PCM chip in score notes (`ScoreNote::chip`).
const CHIP_PCM: u8 = 3;

/// An `[ext.<name>]` table appended to the catalog (rule 14 of spec 013, DT-7).
#[derive(Debug, Clone)]
struct Extension {
    name: String,
    required: bool,
    body: String,
}

/// Audio pack under construction (opaque to C).
#[derive(Debug, Clone)]
pub struct AytherAudioPackBuilder {
    identity: Option<String>,
    pack: AudioPack,
    extensions: Vec<Extension>,
    asset_lengths: HashMap<String, u64>,
}

/// A serialized, validated audio pack (opaque to C).
pub struct AytherAudioPackBytes {
    catalog_toml: CString,
    scores_bin: Vec<u8>,
}

/// One validated serialization: the two files and the reader's warnings.
pub struct BuiltAudioPack {
    /// `audio/catalog.toml` text.
    pub catalog_toml: String,
    /// `audio/scores.bin` bytes.
    pub scores_bin: Vec<u8>,
    /// Warnings the reader emitted (ignored optional extensions).
    pub warnings: Vec<String>,
}

fn lane_from_u8(v: u8) -> Option<LaneKind> {
    match v {
        0 => Some(LaneKind::MainMusic),
        1 => Some(LaneKind::SecondaryMusic),
        2 => Some(LaneKind::Effects),
        3 => Some(LaneKind::Voices),
        _ => None,
    }
}

fn no_variant_from_u8(v: u8) -> Option<NoVariantPolicy> {
    match v {
        0 => Some(NoVariantPolicy::HdUnsynced),
        1 => Some(NoVariantPolicy::Original),
        _ => None,
    }
}

fn fixed_str(buf: &[c_char]) -> String {
    let bytes: Vec<u8> = buf
        .iter()
        .take_while(|&&c| c != 0)
        .map(|&c| c as u8)
        .collect();
    String::from_utf8_lossy(&bytes).into_owned()
}

/// A bare TOML key: what an extension name may be.
fn is_bare_key(name: &str) -> bool {
    !name.is_empty()
        && name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
}

impl AytherAudioPackBuilder {
    /// A builder with no entries. `identity` `None` derives the content identity
    /// from the content at serialization (RF-14.1: it changes with every bake
    /// that changes something).
    pub fn new(identity: Option<String>, effects_limit: u8) -> Self {
        Self {
            identity,
            pack: AudioPack {
                catalog: AudioCatalog {
                    format: FormatHeader {
                        version_major: AUDIO_PACK_FORMAT_MAJOR,
                        version_minor: AUDIO_PACK_FORMAT_MINOR,
                        fingerprint_contract: ENGINE_FINGERPRINT_CONTRACT.to_owned(),
                        content_identity: String::new(),
                    },
                    lanes: LanesConfig {
                        effects: EffectsLaneConfig {
                            max_simultaneous: effects_limit,
                        },
                    },
                    piece: Vec::new(),
                    sequence: Vec::new(),
                    unreplaced_score: Vec::new(),
                    soundfont: Vec::new(),
                },
                scores: Vec::new(),
            },
            extensions: Vec::new(),
            asset_lengths: HashMap::new(),
        }
    }

    /// The pack as described so far.
    pub fn pack(&self) -> &AudioPack {
        &self.pack
    }

    fn piece_mut(&mut self, id: &str) -> Option<&mut Piece> {
        self.pack.catalog.piece.iter_mut().find(|p| p.id == id)
    }

    fn sequence_mut(&mut self, id: &str) -> Option<&mut Sequence> {
        self.pack.catalog.sequence.iter_mut().find(|s| s.id == id)
    }

    fn score_mut(&mut self, id: &str) -> Option<&mut Score> {
        self.pack.scores.iter_mut().find(|s| s.id == id)
    }

    /// Adds a score built from note events (E-2); see [`score_from_note_events`].
    pub fn add_score(&mut self, score: Score) {
        self.pack.scores.push(score);
    }

    /// Adds an `[ext.<name>]` table. False if `name` is not a bare key.
    pub fn add_extension(&mut self, name: &str, required: bool, body: &str) -> bool {
        if !is_bare_key(name) {
            return false;
        }
        self.extensions.push(Extension {
            name: name.to_owned(),
            required,
            body: body.to_owned(),
        });
        true
    }

    fn catalog_text(&self, catalog: &AudioCatalog) -> Result<String, AudioPackError> {
        let mut text = write_catalog_toml(catalog)?;
        for ext in &self.extensions {
            text.push_str(&format!(
                "\n[ext.{}]\nrequired = {}\n{}\n",
                ext.name, ext.required, ext.body
            ));
        }
        Ok(text)
    }

    /// Serializes the pack and validates it as the reader does. The error is
    /// the one [`super::ffi::ayther_audio_pack_open`] would give for the same
    /// bytes, plus `CROSS_HD_POS_OUT_OF_RANGE` when asset lengths are known.
    pub fn build(&self) -> Result<BuiltAudioPack, AudioPackError> {
        let scores_bin = write_scores_bin(&self.pack.scores)?;
        let mut catalog = self.pack.catalog.clone();
        catalog.format.content_identity = match &self.identity {
            Some(identity) => identity.clone(),
            None => {
                let mut hasher = Sha256::new();
                hasher.update(self.catalog_text(&catalog)?.as_bytes());
                hasher.update(&scores_bin);
                format!("{:x}", hasher.finalize())
            }
        };
        let catalog_toml = self.catalog_text(&catalog)?;

        let outcome = open_catalog_with_legacy_check(Some(&catalog_toml), false)?;
        let scores = read_scores_bin(&scores_bin)?;
        let read_back = AudioPack {
            catalog: outcome.catalog,
            scores,
        };
        let lengths = (!self.asset_lengths.is_empty()).then_some(&self.asset_lengths);
        validate_pack(&read_back, lengths)?;
        Ok(BuiltAudioPack {
            catalog_toml,
            scores_bin,
            warnings: outcome.warnings,
        })
    }
}

/// Builds a score from the note events of a captured stretch (E-2, RF-4.13).
///
/// - A note starts at its `note_on` and ends at the `note_off` of its channel;
///   one still sounding at the end has an unknown end ([`UNKNOWN_END_TICK`]).
/// - Ticks are game frames from `first_frame`, the first frame of the stretch.
/// - Intensity changes come from `note_change`; pitch changes do not change the
///   note (RF-2.2).
/// - Notes of untrusted channels are left out: the model never matches them, so
///   they could only be missing notes.
/// - The channel type comes from the chip and channel, and the match rule from
///   the channel type: exact on channels with a pitch (FM, PSG tone, PCM), by
///   instrument on the ones without (DAC, PSG noise), where the pitch says
///   nothing. Relaxing a tonal note is the author's decision (RF-2.2).
/// - Notes are ordered by start tick, then chip and channel.
/// - The Engine does not determine segments yet: the score has one segment that
///   covers it, traversed once, without loop (DT-5). The author divides it.
pub fn score_from_note_events(
    id: &str,
    capture_fps_num: u32,
    capture_fps_den: u32,
    first_frame: u32,
    events: &[AudioNoteEventV2],
    part_id: u32,
) -> Score {
    let mut notes: Vec<ScoreNote> = Vec::new();
    let mut open: HashMap<(u8, u8), usize> = HashMap::new();
    let mut last_tick = 0u64;
    for e in events {
        let tick = u64::from(e.frame.saturating_sub(first_frame));
        last_tick = last_tick.max(tick);
        let key = (e.chip, e.channel);
        match e.kind {
            NOTE_EVENT_V2_ON => {
                if let Some(i) = open.remove(&key) {
                    notes[i].end_tick = tick;
                }
                if e.trusted == 0 {
                    continue;
                }
                let channel_type = channel_type_of(e);
                notes.push(ScoreNote {
                    signature: e.signature,
                    instrument: e.instrument,
                    chip: e.chip,
                    channel: e.channel,
                    channel_type,
                    match_rule: match_rule_of(channel_type),
                    pitch: e.initial_pitch,
                    intensity_eighth_db: e.intensity_eighth_db,
                    start_tick: tick,
                    end_tick: UNKNOWN_END_TICK,
                    part_id,
                    intensity_changes: Vec::new(),
                    variants: Vec::new(),
                });
                open.insert(key, notes.len() - 1);
            }
            NOTE_EVENT_V2_CHANGE => {
                if let Some(&i) = open.get(&key) {
                    let note = &mut notes[i];
                    let last = note
                        .intensity_changes
                        .last()
                        .map_or(note.intensity_eighth_db, |c| c.intensity_eighth_db);
                    if e.intensity_eighth_db != last {
                        note.intensity_changes.push(IntensityChange {
                            tick,
                            intensity_eighth_db: e.intensity_eighth_db,
                        });
                    }
                }
            }
            NOTE_EVENT_V2_OFF => {
                if let Some(i) = open.remove(&key) {
                    notes[i].end_tick = tick.max(notes[i].start_tick);
                }
            }
            _ => {}
        }
    }
    notes.sort_by_key(|n| (n.start_tick, n.chip, n.channel));
    let end = notes
        .iter()
        .map(|n| {
            if n.end_tick == UNKNOWN_END_TICK {
                n.start_tick
            } else {
                n.end_tick
            }
        })
        .max()
        .unwrap_or(0)
        .max(last_tick);
    Score {
        id: id.to_owned(),
        capture_fps_num,
        capture_fps_den,
        notes,
        segments: vec![ScoreSegment {
            id: 1,
            name: "main".to_owned(),
            start_tick: 0,
            end_tick: end,
        }],
        traversals: vec![ScoreTraversal {
            id: 1,
            segment_ids: vec![1],
        }],
        loop_region: None,
    }
}

/// The match rule of a captured note, by its channel type (plan 015, 3.2).
fn match_rule_of(channel_type: ChannelType) -> MatchRule {
    match channel_type {
        ChannelType::Dac | ChannelType::PsgNoise => MatchRule::InstrumentOnly,
        _ => MatchRule::Exact,
    }
}

fn channel_type_of(e: &AudioNoteEventV2) -> ChannelType {
    match e.chip {
        CHIP_FM if e.channel == 5 && e.signature == e.instrument && e.pitch == NO_PITCH => {
            ChannelType::Dac
        }
        CHIP_FM => ChannelType::Fm,
        CHIP_PSG if e.channel == 3 => ChannelType::PsgNoise,
        CHIP_PSG => ChannelType::PsgTone,
        CHIP_PCM => ChannelType::Pcm,
        _ => ChannelType::Fm,
    }
}

// ---------------------------------------------------------------------------
// C ABI
// ---------------------------------------------------------------------------

/// # Safety
/// `p` is NULL or a NUL-terminated string.
unsafe fn opt_str(p: *const c_char) -> Option<String> {
    if p.is_null() {
        return None;
    }
    // SAFETY: caller guarantees a NUL-terminated string.
    unsafe { CStr::from_ptr(p) }
        .to_str()
        .ok()
        .map(str::to_owned)
}

/// # Safety
/// `b` is NULL or a live builder.
unsafe fn builder<'a>(b: *mut AytherAudioPackBuilder) -> Option<&'a mut AytherAudioPackBuilder> {
    // SAFETY: caller guarantees `b` is NULL or live.
    unsafe { b.as_mut() }
}

fn copy_out(dst: *mut c_char, cap: usize, text: &str) {
    if dst.is_null() || cap == 0 {
        return;
    }
    let bytes = text.as_bytes();
    let n = bytes.len().min(cap - 1);
    // SAFETY: caller guarantees `dst` holds `cap` bytes.
    unsafe {
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), dst.cast::<u8>(), n);
        *dst.add(n) = 0;
    }
}

/// # Safety
/// Buffers as in [`ayther_audio_pack_builder_validate`].
unsafe fn report(
    err: &AudioPackError,
    locale_tag: *const c_char,
    out_code: *mut c_char,
    code_cap: usize,
    out_msg: *mut c_char,
    msg_cap: usize,
) {
    // SAFETY: caller guarantees `locale_tag` is NULL or NUL-terminated.
    let tag = unsafe { opt_str(locale_tag) }.unwrap_or_else(|| "en".to_owned());
    let locale = PackLocale::from_tag(&tag);
    copy_out(out_code, code_cap, err.code);
    let message = format!(
        "{} ({})",
        localized_pack_message(err.code, locale),
        err.message
    );
    copy_out(out_msg, msg_cap, &message);
}

/// Creates a builder. `content_identity` NULL or empty derives the identity from
/// the content when the pack is written (RF-14.1). `effects_limit` is the
/// effects lane's limit (`[lanes.effects]`, 1..=32).
///
/// # Safety
/// `content_identity` is NULL or a NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_new(
    content_identity: *const c_char,
    effects_limit: u8,
) -> *mut AytherAudioPackBuilder {
    // SAFETY: caller contract.
    let identity = unsafe { opt_str(content_identity) }.filter(|s| !s.is_empty());
    Box::into_raw(Box::new(AytherAudioPackBuilder::new(
        identity,
        effects_limit,
    )))
}

/// Frees a builder.
///
/// # Safety
/// `b` is NULL or a builder from [`ayther_audio_pack_builder_new`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_free(b: *mut AytherAudioPackBuilder) {
    if !b.is_null() {
        // SAFETY: created by Box::into_raw in `_new`.
        drop(unsafe { Box::from_raw(b) });
    }
}

/// Adds a `[[piece]]`. Uses `id`, `score_id`, `lane`, `priority`, `no_variant`
/// and `crossfade_ms`; the counts are ignored. False on a NULL argument or an
/// unknown lane or policy value.
///
/// # Safety
/// `b` is NULL or live; `info` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_piece(
    b: *mut AytherAudioPackBuilder,
    info: *const AytherAudioPackPieceInfo,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(info)) = (unsafe { builder(b) }, unsafe { info.as_ref() }) else {
        return false;
    };
    let (Some(lane), Some(no_variant)) =
        (lane_from_u8(info.lane), no_variant_from_u8(info.no_variant))
    else {
        return false;
    };
    b.pack.catalog.piece.push(Piece {
        id: fixed_str(&info.id),
        lane,
        score_id: fixed_str(&info.score_id),
        parts: Vec::new(),
        priority: info.priority,
        crossfade_ms: info.crossfade_ms,
        no_variant,
        alternatives: Vec::new(),
    });
    true
}

/// Adds a part to the piece `piece_id`. False if the piece is unknown.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated; `part` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_piece_part(
    b: *mut AytherAudioPackBuilder,
    piece_id: *const c_char,
    part: *const AytherAudioPackPartInfo,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(piece_id), Some(part)) = (
        unsafe { builder(b) },
        unsafe { opt_str(piece_id) },
        unsafe { part.as_ref() },
    ) else {
        return false;
    };
    let Some(piece) = b.piece_mut(&piece_id) else {
        return false;
    };
    piece.parts.push(Part {
        id: part.id,
        name: fixed_str(&part.name),
        fixed: part.fixed != 0,
        independent: part.independent != 0,
    });
    true
}

/// Adds an alternative to the piece `piece_id` (RF-4.9). False if the piece is
/// unknown.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_alternative(
    b: *mut AytherAudioPackBuilder,
    piece_id: *const c_char,
    alternative_id: *const c_char,
    sequence_id: *const c_char,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(piece_id), Some(id), Some(sequence_id)) = (
        unsafe { builder(b) },
        unsafe { opt_str(piece_id) },
        unsafe { opt_str(alternative_id) },
        unsafe { opt_str(sequence_id) },
    ) else {
        return false;
    };
    let Some(piece) = b.piece_mut(&piece_id) else {
        return false;
    };
    piece.alternatives.push(Alternative {
        id,
        sequence_id,
        conditions: Vec::new(),
    });
    true
}

/// Adds a condition to the alternative `alternative_id` of `piece_id`. False if
/// either is unknown.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_alternative_condition(
    b: *mut AytherAudioPackBuilder,
    piece_id: *const c_char,
    alternative_id: *const c_char,
    expression: *const c_char,
    weight: u8,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(piece_id), Some(alt_id), Some(expression)) = (
        unsafe { builder(b) },
        unsafe { opt_str(piece_id) },
        unsafe { opt_str(alternative_id) },
        unsafe { opt_str(expression) },
    ) else {
        return false;
    };
    let Some(alt) = b
        .piece_mut(&piece_id)
        .and_then(|p| p.alternatives.iter_mut().find(|a| a.id == alt_id))
    else {
        return false;
    };
    alt.conditions.push(Condition { expression, weight });
    true
}

/// Adds a `[[sequence]]`. Uses every field but the counts; an empty `piece_id`
/// is an independent or effect Sequence, and `part_id` is read only when
/// `has_part_id` is set. False on a NULL argument or an unknown policy value.
///
/// # Safety
/// `b` is NULL or live; `info` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_sequence(
    b: *mut AytherAudioPackBuilder,
    info: *const AytherAudioPackSequenceInfo,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(info)) = (unsafe { builder(b) }, unsafe { info.as_ref() }) else {
        return false;
    };
    let Some(no_variant) = no_variant_from_u8(info.no_variant) else {
        return false;
    };
    let piece_id = fixed_str(&info.piece_id);
    b.pack.catalog.sequence.push(Sequence {
        id: fixed_str(&info.id),
        piece_id: (!piece_id.is_empty()).then_some(piece_id),
        part_id: (info.has_part_id != 0).then_some(info.part_id),
        score_id: fixed_str(&info.score_id),
        hd_asset_path: fixed_str(&info.hd_asset_path),
        fixed: info.fixed != 0,
        independent: info.independent != 0,
        entry_point_samples: info.entry_point_samples,
        fade_in_ms: info.fade_in_ms,
        fade_out_ms: info.fade_out_ms,
        volume_eighth_db: info.volume_eighth_db,
        no_variant,
        conditions: Vec::new(),
        correspondence_points: Vec::new(),
        tempo_variants: Vec::new(),
    });
    true
}

/// Adds a condition to the Sequence `sequence_id` (RF-4.9). False if unknown.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_sequence_condition(
    b: *mut AytherAudioPackBuilder,
    sequence_id: *const c_char,
    expression: *const c_char,
    weight: u8,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(expression)) = (
        unsafe { builder(b) },
        unsafe { opt_str(sequence_id) },
        unsafe { opt_str(expression) },
    ) else {
        return false;
    };
    let Some(seq) = b.sequence_mut(&id) else {
        return false;
    };
    seq.conditions.push(Condition { expression, weight });
    true
}

/// Adds a correspondence point to the Sequence `sequence_id` (RF-4.7). False if
/// unknown.
///
/// # Safety
/// `b` is NULL or live; `sequence_id` is NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_correspondence(
    b: *mut AytherAudioPackBuilder,
    sequence_id: *const c_char,
    score_tick: u64,
    hd_sample_pos: u64,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id)) = (unsafe { builder(b) }, unsafe { opt_str(sequence_id) }) else {
        return false;
    };
    let Some(seq) = b.sequence_mut(&id) else {
        return false;
    };
    seq.correspondence_points.push(CorrespondencePoint {
        score_tick,
        hd_sample_pos,
    });
    true
}

/// Adds a tempo variant to the Sequence `sequence_id` (RF-4.8). False if
/// unknown.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_tempo_variant(
    b: *mut AytherAudioPackBuilder,
    sequence_id: *const c_char,
    variant_id: *const c_char,
    hd_asset_path: *const c_char,
    ratio_num: u32,
    ratio_den: u32,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(variant_id), Some(path)) = (
        unsafe { builder(b) },
        unsafe { opt_str(sequence_id) },
        unsafe { opt_str(variant_id) },
        unsafe { opt_str(hd_asset_path) },
    ) else {
        return false;
    };
    let Some(seq) = b.sequence_mut(&id) else {
        return false;
    };
    seq.tempo_variants.push(TempoVariant {
        id: variant_id,
        hd_asset_path: path,
        ratio_num,
        ratio_den,
        correspondence_points: Vec::new(),
    });
    true
}

/// Adds a correspondence point to a tempo variant. False if either is unknown.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_tempo_variant_correspondence(
    b: *mut AytherAudioPackBuilder,
    sequence_id: *const c_char,
    variant_id: *const c_char,
    score_tick: u64,
    hd_sample_pos: u64,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(variant_id)) = (
        unsafe { builder(b) },
        unsafe { opt_str(sequence_id) },
        unsafe { opt_str(variant_id) },
    ) else {
        return false;
    };
    let Some(variant) = b
        .sequence_mut(&id)
        .and_then(|s| s.tempo_variants.iter_mut().find(|v| v.id == variant_id))
    else {
        return false;
    };
    variant.correspondence_points.push(CorrespondencePoint {
        score_tick,
        hd_sample_pos,
    });
    true
}

/// Adds an `[[unreplaced_score]]` (RF-4.12). False on an unknown lane.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_unreplaced_score(
    b: *mut AytherAudioPackBuilder,
    id: *const c_char,
    score_id: *const c_char,
    lane: u8,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(score_id), Some(lane)) = (
        unsafe { builder(b) },
        unsafe { opt_str(id) },
        unsafe { opt_str(score_id) },
        lane_from_u8(lane),
    ) else {
        return false;
    };
    b.pack
        .catalog
        .unreplaced_score
        .push(UnreplacedScore { id, score_id, lane });
    true
}

/// Adds a `[[soundfont]]` assignment (RF-3.5). False on an unknown lane.
///
/// # Safety
/// `b` is NULL or live; `id` is NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_soundfont(
    b: *mut AytherAudioPackBuilder,
    id: *const c_char,
    instrument_hash: u64,
    bank: u16,
    preset: u16,
    gain_eighth_db: i16,
    lane: u8,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(lane)) = (
        unsafe { builder(b) },
        unsafe { opt_str(id) },
        lane_from_u8(lane),
    ) else {
        return false;
    };
    b.pack.catalog.soundfont.push(SoundFontAssignment {
        id,
        instrument_hash,
        bank,
        preset,
        gain_eighth_db,
        lane,
    });
    true
}

/// Adds a score. Uses `id`, the capture rate and the loop; the counts are
/// ignored. Notes, segments and traversals are added after it.
///
/// # Safety
/// `b` is NULL or live; `info` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_score(
    b: *mut AytherAudioPackBuilder,
    info: *const AytherAudioPackScoreInfo,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(info)) = (unsafe { builder(b) }, unsafe { info.as_ref() }) else {
        return false;
    };
    b.pack.scores.push(Score {
        id: fixed_str(&info.id),
        capture_fps_num: info.capture_fps_num,
        capture_fps_den: info.capture_fps_den,
        notes: Vec::new(),
        segments: Vec::new(),
        traversals: Vec::new(),
        loop_region: (info.has_loop != 0).then_some(ScoreLoop {
            entry_segment_id: info.loop_entry_segment_id,
            loop_start_segment_id: info.loop_start_segment_id,
            loop_end_segment_id: info.loop_end_segment_id,
        }),
    });
    true
}

/// Appends a note to the score `score_id`. `variant_count` is ignored: variants
/// are added with [`ayther_audio_pack_builder_add_note_variant`]. False if the
/// score is unknown or a channel type or match rule value is unknown.
///
/// # Safety
/// `b` is NULL or live; `score_id` is NULL or NUL-terminated; `note` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_note(
    b: *mut AytherAudioPackBuilder,
    score_id: *const c_char,
    note: *const AytherAudioPackNoteInfo,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(n)) = (
        unsafe { builder(b) },
        unsafe { opt_str(score_id) },
        unsafe { note.as_ref() },
    ) else {
        return false;
    };
    let (Some(channel_type), Some(match_rule)) = (
        ChannelType::from_u8(n.channel_type),
        MatchRule::from_u8(n.match_rule),
    ) else {
        return false;
    };
    let Some(score) = b.score_mut(&id) else {
        return false;
    };
    score.notes.push(ScoreNote {
        signature: n.signature,
        instrument: n.instrument,
        chip: n.chip,
        channel: n.channel,
        channel_type,
        match_rule,
        pitch: n.pitch,
        intensity_eighth_db: n.intensity_eighth_db,
        start_tick: n.start_tick,
        end_tick: n.end_tick,
        part_id: n.part_id,
        intensity_changes: Vec::new(),
        variants: Vec::new(),
    });
    true
}

/// Adds an intensity change to note `note_index` of `score_id`. False if
/// either is unknown.
///
/// # Safety
/// `b` is NULL or live; `score_id` is NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_intensity_change(
    b: *mut AytherAudioPackBuilder,
    score_id: *const c_char,
    note_index: u32,
    tick: u64,
    intensity_eighth_db: i16,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id)) = (unsafe { builder(b) }, unsafe { opt_str(score_id) }) else {
        return false;
    };
    let Some(note) = b
        .score_mut(&id)
        .and_then(|s| s.notes.get_mut(note_index as usize))
    else {
        return false;
    };
    note.intensity_changes.push(IntensityChange {
        tick,
        intensity_eighth_db,
    });
    true
}

/// Adds a variant to note `note_index` of `score_id` (RF-2.2). False if either
/// is unknown or the match rule value is unknown.
///
/// # Safety
/// `b` is NULL or live; `score_id` is NULL or NUL-terminated; `variant` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_note_variant(
    b: *mut AytherAudioPackBuilder,
    score_id: *const c_char,
    note_index: u32,
    variant: *const AytherAudioPackNoteVariantInfo,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(v)) = (
        unsafe { builder(b) },
        unsafe { opt_str(score_id) },
        unsafe { variant.as_ref() },
    ) else {
        return false;
    };
    let Some(match_rule) = MatchRule::from_u8(v.match_rule) else {
        return false;
    };
    let Some(note) = b
        .score_mut(&id)
        .and_then(|s| s.notes.get_mut(note_index as usize))
    else {
        return false;
    };
    note.variants.push(NoteVariant {
        signature: v.signature,
        instrument: v.instrument,
        pitch: v.pitch,
        match_rule,
    });
    true
}

/// Adds a segment to the score `score_id`. False if unknown.
///
/// # Safety
/// `b` is NULL or live; `score_id` is NULL or NUL-terminated; `segment` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_segment(
    b: *mut AytherAudioPackBuilder,
    score_id: *const c_char,
    segment: *const AytherAudioPackSegmentInfo,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id), Some(seg)) = (
        unsafe { builder(b) },
        unsafe { opt_str(score_id) },
        unsafe { segment.as_ref() },
    ) else {
        return false;
    };
    let Some(score) = b.score_mut(&id) else {
        return false;
    };
    score.segments.push(ScoreSegment {
        id: seg.id,
        name: fixed_str(&seg.name),
        start_tick: seg.start_tick,
        end_tick: seg.end_tick,
    });
    true
}

/// Adds a traversal (ordered segment ids) to the score `score_id`. False if
/// unknown.
///
/// # Safety
/// `b` is NULL or live; `score_id` is NULL or NUL-terminated; `segment_ids`
/// holds `count` values (or is NULL with `count == 0`).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_traversal(
    b: *mut AytherAudioPackBuilder,
    score_id: *const c_char,
    traversal_id: u32,
    segment_ids: *const u32,
    count: u32,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id)) = (unsafe { builder(b) }, unsafe { opt_str(score_id) }) else {
        return false;
    };
    if segment_ids.is_null() && count != 0 {
        return false;
    }
    let ids = if count == 0 {
        Vec::new()
    } else {
        // SAFETY: caller guarantees `count` values.
        unsafe { std::slice::from_raw_parts(segment_ids, count as usize) }.to_vec()
    };
    let Some(score) = b.score_mut(&id) else {
        return false;
    };
    score.traversals.push(ScoreTraversal {
        id: traversal_id,
        segment_ids: ids,
    });
    true
}

/// Adds the score `score_id` built from the note events of a captured stretch
/// (E-2, RF-4.13): the same events the session publishes and the model
/// consumes. `first_frame` is the first frame of the stretch (tick 0) and
/// `part_id` the part every note belongs to (0 = none). See
/// [`score_from_note_events`] for the rules.
///
/// # Safety
/// `b` is NULL or live; `score_id` is NULL or NUL-terminated; `events` holds
/// `count` events (or is NULL with `count == 0`).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_score_from_notes(
    b: *mut AytherAudioPackBuilder,
    score_id: *const c_char,
    capture_fps_num: u32,
    capture_fps_den: u32,
    first_frame: u32,
    events: *const AudioNoteEventV2,
    count: u32,
    part_id: u32,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(id)) = (unsafe { builder(b) }, unsafe { opt_str(score_id) }) else {
        return false;
    };
    if events.is_null() && count != 0 {
        return false;
    }
    let slice = if count == 0 {
        &[][..]
    } else {
        // SAFETY: caller guarantees `count` events.
        unsafe { std::slice::from_raw_parts(events, count as usize) }
    };
    b.add_score(score_from_note_events(
        &id,
        capture_fps_num,
        capture_fps_den,
        first_frame,
        slice,
        part_id,
    ));
    true
}

/// Adds an `[ext.<name>]` table (rule 14 of spec 013): `body` is TOML key/value
/// lines. With `required = false` an Engine that does not know it ignores it;
/// with `true` it rejects the pack. False if `name` is not a bare TOML key.
///
/// # Safety
/// `b` is NULL or live; strings are NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_add_extension(
    b: *mut AytherAudioPackBuilder,
    name: *const c_char,
    required: bool,
    body_toml: *const c_char,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(name)) = (unsafe { builder(b) }, unsafe { opt_str(name) }) else {
        return false;
    };
    // SAFETY: caller contract.
    let body = unsafe { opt_str(body_toml) }.unwrap_or_default();
    b.add_extension(&name, required, &body)
}

/// Declares the length of an HD asset in native samples, so the validation
/// checks the positions inside it (`CROSS_HD_POS_OUT_OF_RANGE`, RF-14.4).
///
/// # Safety
/// `b` is NULL or live; `hd_asset_path` is NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_set_asset_length(
    b: *mut AytherAudioPackBuilder,
    hd_asset_path: *const c_char,
    samples: u64,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(path)) = (unsafe { builder(b) }, unsafe { opt_str(hd_asset_path) }) else {
        return false;
    };
    b.asset_lengths.insert(path, samples);
    true
}

/// Validates the pack as the reader would. On failure writes the stable code
/// and the localized message (`locale_tag` `"en"` or `"es"`, NULL = English).
///
/// # Safety
/// `b` is NULL or live; the output buffers are NULL or hold their capacity.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_validate(
    b: *const AytherAudioPackBuilder,
    locale_tag: *const c_char,
    out_err_code: *mut c_char,
    err_code_cap: usize,
    out_err_msg: *mut c_char,
    err_msg_cap: usize,
) -> bool {
    // SAFETY: caller contract.
    let Some(b) = (unsafe { b.as_ref() }) else {
        return false;
    };
    match b.build() {
        Ok(_) => true,
        Err(err) => {
            // SAFETY: caller contract.
            unsafe {
                report(
                    &err,
                    locale_tag,
                    out_err_code,
                    err_code_cap,
                    out_err_msg,
                    err_msg_cap,
                )
            };
            false
        }
    }
}

fn write_atomic(dir: &Path, built: &BuiltAudioPack) -> std::io::Result<()> {
    let audio = dir.join("audio");
    std::fs::create_dir_all(&audio)?;
    let catalog = audio.join("catalog.toml");
    let scores = audio.join("scores.bin");
    let catalog_tmp = audio.join("catalog.toml.tmp");
    let scores_tmp = audio.join("scores.bin.tmp");
    std::fs::write(&catalog_tmp, built.catalog_toml.as_bytes())?;
    std::fs::write(&scores_tmp, &built.scores_bin)?;
    std::fs::rename(&scores_tmp, &scores)?;
    std::fs::rename(&catalog_tmp, &catalog)?;
    Ok(())
}

/// Validates the pack and writes `<dir>/audio/catalog.toml` and
/// `<dir>/audio/scores.bin`, each through a temporary file and a rename. A
/// rejected pack writes nothing. An I/O failure reports `AUDIO_PACK_WRITE_FAILED`.
///
/// # Safety
/// As [`ayther_audio_pack_builder_validate`]; `dir` is NULL or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_write(
    b: *const AytherAudioPackBuilder,
    dir: *const c_char,
    locale_tag: *const c_char,
    out_err_code: *mut c_char,
    err_code_cap: usize,
    out_err_msg: *mut c_char,
    err_msg_cap: usize,
) -> bool {
    // SAFETY: caller contract.
    let (Some(b), Some(dir)) = (unsafe { b.as_ref() }, unsafe { opt_str(dir) }) else {
        return false;
    };
    let result = b.build().and_then(|built| {
        write_atomic(Path::new(&dir), &built)
            .map_err(|e| AudioPackError::new("AUDIO_PACK_WRITE_FAILED", e.to_string()))
    });
    match result {
        Ok(()) => true,
        Err(err) => {
            // SAFETY: caller contract.
            unsafe {
                report(
                    &err,
                    locale_tag,
                    out_err_code,
                    err_code_cap,
                    out_err_msg,
                    err_msg_cap,
                )
            };
            false
        }
    }
}

/// Validates the pack and returns its two files in memory (the Lab's preview,
/// DT-4), or NULL with the error. Free it with [`ayther_audio_pack_bytes_free`].
///
/// # Safety
/// As [`ayther_audio_pack_builder_validate`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_builder_serialize(
    b: *const AytherAudioPackBuilder,
    locale_tag: *const c_char,
    out_err_code: *mut c_char,
    err_code_cap: usize,
    out_err_msg: *mut c_char,
    err_msg_cap: usize,
) -> *mut AytherAudioPackBytes {
    // SAFETY: caller contract.
    let Some(b) = (unsafe { b.as_ref() }) else {
        return std::ptr::null_mut();
    };
    let result = b.build().and_then(|built| {
        CString::new(built.catalog_toml)
            .map(|catalog_toml| AytherAudioPackBytes {
                catalog_toml,
                scores_bin: built.scores_bin,
            })
            .map_err(|_| AudioPackError::new("CATALOG_PARSE_ERROR", "catalog holds a NUL byte"))
    });
    match result {
        Ok(bytes) => Box::into_raw(Box::new(bytes)),
        Err(err) => {
            // SAFETY: caller contract.
            unsafe {
                report(
                    &err,
                    locale_tag,
                    out_err_code,
                    err_code_cap,
                    out_err_msg,
                    err_msg_cap,
                )
            };
            std::ptr::null_mut()
        }
    }
}

/// The `audio/catalog.toml` text of serialized bytes (NUL-terminated), valid
/// until they are freed.
///
/// # Safety
/// `bytes` is NULL or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_bytes_catalog(
    bytes: *const AytherAudioPackBytes,
) -> *const c_char {
    // SAFETY: caller contract.
    unsafe { bytes.as_ref() }.map_or(std::ptr::null(), |b| b.catalog_toml.as_ptr())
}

/// The `audio/scores.bin` bytes of serialized bytes; `out_len` receives their
/// length. Valid until they are freed.
///
/// # Safety
/// `bytes` is NULL or live; `out_len` is NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_bytes_scores(
    bytes: *const AytherAudioPackBytes,
    out_len: *mut usize,
) -> *const u8 {
    // SAFETY: caller contract.
    let Some(b) = (unsafe { bytes.as_ref() }) else {
        return std::ptr::null();
    };
    if !out_len.is_null() {
        // SAFETY: caller contract.
        unsafe { *out_len = b.scores_bin.len() };
    }
    b.scores_bin.as_ptr()
}

/// Frees serialized bytes.
///
/// # Safety
/// `bytes` is NULL or from [`ayther_audio_pack_builder_serialize`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_bytes_free(bytes: *mut AytherAudioPackBytes) {
    if !bytes.is_null() {
        // SAFETY: created by Box::into_raw in `_serialize`.
        drop(unsafe { Box::from_raw(bytes) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn event(kind: u8, frame: u32, chip: u8, channel: u8, pitch: u8) -> AudioNoteEventV2 {
        AudioNoteEventV2 {
            signature: 0x1000 + u64::from(chip) * 16 + u64::from(channel),
            instrument: 0xA000 + u64::from(channel),
            frame,
            cycle: 0,
            kind,
            chip,
            channel,
            pitch,
            initial_pitch: pitch,
            trusted: 1,
            intensity_eighth_db: -8,
            _pad: 0,
        }
    }

    /// T-3 (spec 015 AL-1.05): a score from synthetic note events.
    #[test]
    fn t3_score_from_note_events() {
        let mut dac = event(NOTE_EVENT_V2_ON, 112, CHIP_FM, 5, NO_PITCH);
        dac.instrument = dac.signature;
        let mut untrusted = event(NOTE_EVENT_V2_ON, 104, CHIP_FM, 2, 50);
        untrusted.trusted = 0;
        let mut louder = event(NOTE_EVENT_V2_CHANGE, 104, CHIP_FM, 0, 62);
        louder.intensity_eighth_db = -16;
        let events = [
            // Out of order on purpose: PSG first in the stream at frame 106.
            event(NOTE_EVENT_V2_ON, 102, CHIP_FM, 0, 60),
            untrusted,
            louder,
            event(NOTE_EVENT_V2_ON, 106, CHIP_PSG, 0, 72),
            event(NOTE_EVENT_V2_ON, 106, CHIP_PSG, 3, NO_PITCH),
            event(NOTE_EVENT_V2_ON, 104, CHIP_FM, 1, 64),
            event(NOTE_EVENT_V2_OFF, 108, CHIP_FM, 0, 62),
            event(NOTE_EVENT_V2_OFF, 109, CHIP_PSG, 0, 72),
            dac,
        ];
        let score = score_from_note_events("s", 60, 1, 100, &events, 3);
        assert_eq!(score.capture_fps_num, 60);
        let starts: Vec<u64> = score.notes.iter().map(|n| n.start_tick).collect();
        assert_eq!(
            starts,
            vec![2, 4, 6, 6, 12],
            "ordered by tick, from first_frame"
        );
        assert_eq!(score.notes.len(), 5, "the untrusted note is left out");
        let fm0 = &score.notes[0];
        assert_eq!(
            (fm0.end_tick, fm0.pitch),
            (8, 60),
            "ends at its note_off; initial pitch"
        );
        assert_eq!(
            fm0.intensity_changes.len(),
            1,
            "the change of intensity is kept"
        );
        assert_eq!(fm0.intensity_changes[0].intensity_eighth_db, -16);
        assert_eq!(score.notes[1].end_tick, UNKNOWN_END_TICK, "still sounding");
        let types: Vec<ChannelType> = score.notes.iter().map(|n| n.channel_type).collect();
        assert_eq!(
            types,
            vec![
                ChannelType::Fm,
                ChannelType::Fm,
                ChannelType::PsgTone,
                ChannelType::PsgNoise,
                ChannelType::Dac
            ]
        );
        let rules: Vec<MatchRule> = score.notes.iter().map(|n| n.match_rule).collect();
        assert_eq!(
            rules,
            vec![
                MatchRule::Exact,
                MatchRule::Exact,
                MatchRule::Exact,
                MatchRule::InstrumentOnly,
                MatchRule::InstrumentOnly
            ],
            "the match rule follows the channel type"
        );
        assert!(score.notes.iter().all(|n| n.part_id == 3));
        assert_eq!(
            score.segments.len(),
            1,
            "one segment when none is determined"
        );
        assert_eq!(
            (score.segments[0].start_tick, score.segments[0].end_tick),
            (0, 12)
        );
        assert_eq!(score.traversals[0].segment_ids, vec![1]);
        assert!(score.loop_region.is_none());

        // The score is valid for the format.
        let mut b = AytherAudioPackBuilder::new(Some("t3".into()), 8);
        b.add_score(score);
        b.pack.catalog.unreplaced_score.push(UnreplacedScore {
            id: "u".into(),
            score_id: "s".into(),
            lane: LaneKind::Effects,
        });
        b.build().expect("the captured score is a valid pack");
    }

    #[test]
    fn derived_identity_follows_the_content() {
        let mut a = AytherAudioPackBuilder::new(None, 8);
        let first = a.build().unwrap();
        let again = a.build().unwrap();
        assert_eq!(first.catalog_toml, again.catalog_toml, "deterministic");
        a.pack.catalog.lanes.effects.max_simultaneous = 9;
        let changed = a.build().unwrap();
        assert_ne!(first.catalog_toml, changed.catalog_toml);
        assert!(!first.catalog_toml.contains("content_identity = \"\""));
    }

    #[test]
    fn extension_names_are_bare_keys() {
        let mut b = AytherAudioPackBuilder::new(Some("x".into()), 8);
        assert!(!b.add_extension("lab transpose", false, ""));
        assert!(b.add_extension("lab_transpose", false, "a = 1"));
        let built = b.build().unwrap();
        assert_eq!(
            built.warnings.len(),
            1,
            "an optional extension is ignored with a warning"
        );
    }
}
