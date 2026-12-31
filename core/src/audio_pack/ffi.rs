//! Single C-ABI entry point for opening, validating, inspecting, and freeing v2 audio packs (T-1.12).

use super::catalog::open_catalog_with_legacy_check;
use super::l10n::{PackLocale, localized_pack_message};
use super::scores_bin::read_scores_bin;
use super::types::{AudioPack, AudioPackError};
use super::validate::validate_pack;
use super::writer::write_catalog_toml;

use std::ffi::CStr;
use std::os::raw::c_char;

/// Opaque handle to a validated, immutable v2 audio pack.
pub struct AytherAudioPack {
    /// Validated pack data.
    pub pack: AudioPack,
    /// Non-fatal warnings emitted while loading extensions.
    pub warnings: Vec<String>,
}

/// C-ABI summary of a piece in the catalog.
#[repr(C)]
pub struct AytherAudioPackPieceInfo {
    /// Piece identifier (NUL-terminated UTF-8).
    pub id: [c_char; 128],
    /// Referenced score identifier (NUL-terminated UTF-8).
    pub score_id: [c_char; 128],
    /// Lane (`0`=main_music, `1`=secondary_music, `2`=effects, `3`=voices).
    pub lane: u8,
    /// Priority (`0..=255`).
    pub priority: u8,
    /// Fallback policy (`0`=hd_unsynced, `1`=original).
    pub no_variant: u8,
    /// Reserved alignment byte.
    pub _pad: u8,
    /// Crossfade duration in milliseconds.
    pub crossfade_ms: u32,
    /// Number of parts in this piece.
    pub part_count: u32,
    /// Number of alternatives in this piece.
    pub alternative_count: u32,
}

/// C-ABI summary of a part belonging to a piece.
#[repr(C)]
pub struct AytherAudioPackPartInfo {
    /// Numeric part id referenced by score notes.
    pub id: u32,
    /// Fixed (`1`) or dynamic (`0`).
    pub fixed: u8,
    /// Independent (`1`) or linked (`0`).
    pub independent: u8,
    /// Reserved alignment bytes.
    pub _pad: [u8; 2],
    /// Part name (NUL-terminated UTF-8).
    pub name: [c_char; 128],
}

/// C-ABI summary of a sequence in the catalog.
#[repr(C)]
pub struct AytherAudioPackSequenceInfo {
    /// Sequence identifier.
    pub id: [c_char; 128],
    /// Owning piece identifier (empty if standalone).
    pub piece_id: [c_char; 128],
    /// Score identifier.
    pub score_id: [c_char; 128],
    /// HD asset path.
    pub hd_asset_path: [c_char; 256],
    /// Entry point in native HD samples.
    pub entry_point_samples: u64,
    /// Fade-in duration in ms.
    pub fade_in_ms: u16,
    /// Fade-out duration in ms.
    pub fade_out_ms: u16,
    /// Authored volume offset in 0.125 dB steps.
    pub volume_eighth_db: i16,
    /// Fixed (`1`) or dynamic (`0`).
    pub fixed: u8,
    /// Independent (`1`) or linked (`0`).
    pub independent: u8,
    /// Fallback policy (`0`=hd_unsynced, `1`=original).
    pub no_variant: u8,
    /// `1` when `part_id` is declared, `0` otherwise.
    pub has_part_id: u8,
    /// `1` when an alternative of its piece targets this sequence (read-only;
    /// the builder ignores it).
    pub is_alternative: u8,
    /// Reserved alignment byte.
    pub _pad: u8,
    /// Number of conditions.
    pub condition_count: u32,
    /// Number of correspondence points.
    pub correspondence_count: u32,
    /// Number of tempo variants.
    pub tempo_variant_count: u32,
    /// Part of the owning piece this sequence plays (valid when `has_part_id`).
    pub part_id: u32,
}

/// C-ABI summary of a score in `audio/scores.bin`.
#[repr(C)]
pub struct AytherAudioPackScoreInfo {
    /// Score identifier.
    pub id: [c_char; 128],
    /// Capture FPS numerator.
    pub capture_fps_num: u32,
    /// Capture FPS denominator.
    pub capture_fps_den: u32,
    /// Number of notes.
    pub note_count: u32,
    /// Number of segments.
    pub segment_count: u32,
    /// Number of traversals.
    pub traversal_count: u32,
    /// Loop entry segment id (`0` if no loop).
    pub loop_entry_segment_id: u32,
    /// Loop start segment id.
    pub loop_start_segment_id: u32,
    /// Loop end segment id.
    pub loop_end_segment_id: u32,
    /// Whether `loop_region` is present (`1`) or absent (`0`).
    pub has_loop: u8,
    /// Reserved alignment bytes.
    pub _pad: [u8; 3],
}

/// C-ABI representation of a score note.
#[repr(C)]
pub struct AytherAudioPackNoteInfo {
    /// Event signature at key-on.
    pub signature: u64,
    /// Instrument identity.
    pub instrument: u64,
    /// Start tick in game time.
    pub start_tick: u64,
    /// End tick in game time (`u64::MAX` = unknown end).
    pub end_tick: u64,
    /// Owning part id.
    pub part_id: u32,
    /// Initial intensity in 0.125 dB steps.
    pub intensity_eighth_db: i16,
    /// Chip (`0`=FM, `1`=PSG, `3`=PCM).
    pub chip: u8,
    /// Channel index.
    pub channel: u8,
    /// Channel type (`ChannelType`).
    pub channel_type: u8,
    /// Match rule (`MatchRule`).
    pub match_rule: u8,
    /// Initial MIDI pitch (`255` = no pitch).
    pub pitch: u8,
    /// Number of declared variants.
    pub variant_count: u8,
}

/// C-ABI representation of a note variant.
#[repr(C)]
pub struct AytherAudioPackNoteVariantInfo {
    /// Variant signature.
    pub signature: u64,
    /// Variant instrument.
    pub instrument: u64,
    /// Variant pitch.
    pub pitch: u8,
    /// Variant match rule.
    pub match_rule: u8,
    /// Reserved alignment bytes.
    pub _pad: [u8; 6],
}

/// C-ABI representation of a score segment.
#[repr(C)]
pub struct AytherAudioPackSegmentInfo {
    /// Segment id.
    pub id: u32,
    /// Reserved alignment bytes.
    pub _pad: u32,
    /// Start tick.
    pub start_tick: u64,
    /// End tick.
    pub end_tick: u64,
    /// Segment name.
    pub name: [c_char; 128],
}

fn copy_cstr_buf(dst: *mut c_char, cap: usize, text: &str) -> usize {
    if dst.is_null() || cap == 0 {
        return 0;
    }
    let bytes = text.as_bytes();
    let n = bytes.len().min(cap - 1);
    // SAFETY: Caller guarantees `dst` is valid for `cap` bytes.
    unsafe {
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), dst.cast::<u8>(), n);
        *dst.add(n) = 0;
    }
    n
}

fn write_fixed_str<const N: usize>(dst: &mut [c_char; N], text: &str) {
    dst.fill(0);
    let bytes = text.as_bytes();
    let n = bytes.len().min(N - 1);
    for i in 0..n {
        dst[i] = bytes[i] as c_char;
    }
}

fn write_error(
    err: &AudioPackError,
    locale: PackLocale,
    out_code: *mut c_char,
    code_cap: usize,
    out_msg: *mut c_char,
    msg_cap: usize,
) {
    copy_cstr_buf(out_code, code_cap, err.code);
    let loc_msg = localized_pack_message(err.code, locale);
    let combined = format!("{loc_msg} ({})", err.message);
    copy_cstr_buf(out_msg, msg_cap, &combined);
}

/// Opens, parses, and cross-validates a v2 audio pack. Returns NULL on failure and writes
/// the stable error code and localized message without retaining any heap allocations.
///
/// # Safety
///
/// Pointer arguments must be valid for their declared lengths or NULL when optional/unused.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_open(
    catalog_toml: *const c_char,
    has_legacy_audio_events: bool,
    scores_bin: *const u8,
    scores_len: usize,
    locale_tag: *const c_char,
    out_err_code: *mut c_char,
    err_code_cap: usize,
    out_err_msg: *mut c_char,
    err_msg_cap: usize,
) -> *mut AytherAudioPack {
    let locale = if locale_tag.is_null() {
        PackLocale::En
    } else {
        // SAFETY: Caller guarantees NUL-terminated C string.
        let tag = unsafe { CStr::from_ptr(locale_tag) }
            .to_str()
            .unwrap_or("en");
        PackLocale::from_tag(tag)
    };

    let catalog_opt = if catalog_toml.is_null() {
        None
    } else {
        // SAFETY: Caller guarantees NUL-terminated C string.
        match unsafe { CStr::from_ptr(catalog_toml) }.to_str() {
            Ok(s) => Some(s),
            Err(_) => {
                let err =
                    AudioPackError::new("CATALOG_PARSE_ERROR", "catalog.toml is not valid UTF-8");
                write_error(
                    &err,
                    locale,
                    out_err_code,
                    err_code_cap,
                    out_err_msg,
                    err_msg_cap,
                );
                return std::ptr::null_mut();
            }
        }
    };

    let cat_outcome = match open_catalog_with_legacy_check(catalog_opt, has_legacy_audio_events) {
        Ok(o) => o,
        Err(err) => {
            write_error(
                &err,
                locale,
                out_err_code,
                err_code_cap,
                out_err_msg,
                err_msg_cap,
            );
            return std::ptr::null_mut();
        }
    };

    if scores_bin.is_null() || scores_len == 0 {
        let err = AudioPackError::new("SCORES_TRUNCATED", "scores.bin buffer is empty or null");
        write_error(
            &err,
            locale,
            out_err_code,
            err_code_cap,
            out_err_msg,
            err_msg_cap,
        );
        return std::ptr::null_mut();
    }
    // SAFETY: Caller guarantees `scores_bin` points to `scores_len` valid bytes.
    let scores_slice = unsafe { std::slice::from_raw_parts(scores_bin, scores_len) };
    let scores = match read_scores_bin(scores_slice) {
        Ok(s) => s,
        Err(err) => {
            write_error(
                &err,
                locale,
                out_err_code,
                err_code_cap,
                out_err_msg,
                err_msg_cap,
            );
            return std::ptr::null_mut();
        }
    };

    let pack = AudioPack {
        catalog: cat_outcome.catalog,
        scores,
    };
    if let Err(err) = validate_pack(&pack, None) {
        write_error(
            &err,
            locale,
            out_err_code,
            err_code_cap,
            out_err_msg,
            err_msg_cap,
        );
        return std::ptr::null_mut();
    }

    Box::into_raw(Box::new(AytherAudioPack {
        pack,
        warnings: cat_outcome.warnings,
    }))
}

/// Frees an [`AytherAudioPack`] handle returned by [`ayther_audio_pack_open`].
///
/// # Safety
///
/// `pack` must be NULL or a live pointer returned by [`ayther_audio_pack_open`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_free(pack: *mut AytherAudioPack) {
    if !pack.is_null() {
        // SAFETY: Pointer came from `Box::into_raw`.
        drop(unsafe { Box::from_raw(pack) });
    }
}

/// Returns the number of non-fatal warnings emitted while loading `pack`.
///
/// # Safety
///
/// `pack` must be NULL or a valid [`AytherAudioPack`] pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_warning_count(pack: *const AytherAudioPack) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    unsafe { (*pack).warnings.len() as u32 }
}

/// Copies warning `idx` into `out` and returns bytes written (excluding NUL).
///
/// # Safety
///
/// `pack` and `out` must be valid for their declared capacities.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_warning_at(
    pack: *const AytherAudioPack,
    idx: u32,
    out: *mut c_char,
    cap: usize,
) -> usize {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    let p = unsafe { &*pack };
    p.warnings
        .get(idx as usize)
        .map_or(0, |w| copy_cstr_buf(out, cap, w))
}

/// Returns the pack's `[lanes.effects].max_simultaneous` limit (`0` if `pack` is null).
///
/// # Safety
///
/// `pack` must be NULL or a valid [`AytherAudioPack`] pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_effects_limit(pack: *const AytherAudioPack) -> u8 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    unsafe { (*pack).pack.catalog.lanes.effects.max_simultaneous }
}

/// Copies the pack's `content_identity` into `out` and returns bytes written.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_content_identity(
    pack: *const AytherAudioPack,
    out: *mut c_char,
    cap: usize,
) -> usize {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    let p = unsafe { &*pack };
    copy_cstr_buf(out, cap, &p.pack.catalog.format.content_identity)
}

/// Exports the loaded catalog back to TOML text (RF-14.6). Pass `cap = 0` to query length.
///
/// # Safety
///
/// `pack` must be valid; `out` must be valid for `cap` bytes when `cap > 0`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_export_catalog_toml(
    pack: *const AytherAudioPack,
    out: *mut c_char,
    cap: usize,
) -> usize {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    let p = unsafe { &*pack };
    let Ok(toml) = write_catalog_toml(&p.pack.catalog) else {
        return 0;
    };
    let len = toml.len();
    if cap > 0 && !out.is_null() {
        copy_cstr_buf(out, cap, &toml);
    }
    len
}

/// Returns the number of pieces in `pack`.
///
/// # Safety
///
/// `pack` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_piece_count(pack: *const AytherAudioPack) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    unsafe { (*pack).pack.catalog.piece.len() as u32 }
}

/// Fills `out` with piece `idx`. Returns `false` if out of range.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_piece_at(
    pack: *const AytherAudioPack,
    idx: u32,
    out: *mut AytherAudioPackPieceInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(piece) = p.pack.catalog.piece.get(idx as usize) else {
        return false;
    };
    let mut info = AytherAudioPackPieceInfo {
        id: [0; 128],
        score_id: [0; 128],
        lane: piece.lane as u8,
        priority: piece.priority,
        no_variant: piece.no_variant as u8,
        _pad: 0,
        crossfade_ms: piece.crossfade_ms,
        part_count: piece.parts.len() as u32,
        alternative_count: piece.alternatives.len() as u32,
    };
    write_fixed_str(&mut info.id, &piece.id);
    write_fixed_str(&mut info.score_id, &piece.score_id);
    // SAFETY: `out` is non-null and properly aligned.
    unsafe { *out = info };
    true
}

/// Fills `out` with part `part_idx` of piece `piece_idx`.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_piece_part_at(
    pack: *const AytherAudioPack,
    piece_idx: u32,
    part_idx: u32,
    out: *mut AytherAudioPackPartInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(part) = p
        .pack
        .catalog
        .piece
        .get(piece_idx as usize)
        .and_then(|pc| pc.parts.get(part_idx as usize))
    else {
        return false;
    };
    let mut info = AytherAudioPackPartInfo {
        id: part.id,
        fixed: u8::from(part.fixed),
        independent: u8::from(part.independent),
        _pad: [0; 2],
        name: [0; 128],
    };
    write_fixed_str(&mut info.name, &part.name);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// Returns the number of sequences in `pack`.
///
/// # Safety
///
/// `pack` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_sequence_count(pack: *const AytherAudioPack) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    unsafe { (*pack).pack.catalog.sequence.len() as u32 }
}

/// Fills `out` with sequence `idx`.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_sequence_at(
    pack: *const AytherAudioPack,
    idx: u32,
    out: *mut AytherAudioPackSequenceInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(seq) = p.pack.catalog.sequence.get(idx as usize) else {
        return false;
    };
    let mut info = AytherAudioPackSequenceInfo {
        id: [0; 128],
        piece_id: [0; 128],
        score_id: [0; 128],
        hd_asset_path: [0; 256],
        entry_point_samples: seq.entry_point_samples,
        fade_in_ms: seq.fade_in_ms,
        fade_out_ms: seq.fade_out_ms,
        volume_eighth_db: seq.volume_eighth_db,
        fixed: u8::from(seq.fixed),
        independent: u8::from(seq.independent),
        no_variant: seq.no_variant as u8,
        has_part_id: u8::from(seq.part_id.is_some()),
        is_alternative: u8::from(seq.piece_id.as_deref().is_some_and(|pid| {
            p.pack.catalog.piece.iter().any(|piece| {
                piece.id == pid && piece.alternatives.iter().any(|a| a.sequence_id == seq.id)
            })
        })),
        _pad: 0,
        condition_count: seq.conditions.len() as u32,
        correspondence_count: seq.correspondence_points.len() as u32,
        tempo_variant_count: seq.tempo_variants.len() as u32,
        part_id: seq.part_id.unwrap_or(0),
    };
    write_fixed_str(&mut info.id, &seq.id);
    if let Some(pid) = &seq.piece_id {
        write_fixed_str(&mut info.piece_id, pid);
    }
    write_fixed_str(&mut info.score_id, &seq.score_id);
    write_fixed_str(&mut info.hd_asset_path, &seq.hd_asset_path);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// Reads correspondence point `point_idx` of sequence `seq_idx` (its own
/// points, `variant_idx < 0`) or of its tempo variant `variant_idx`.
fn correspondence_of(
    pack: &AytherAudioPack,
    seq_idx: u32,
    variant_idx: i32,
    point_idx: u32,
) -> Option<&super::types::CorrespondencePoint> {
    let seq = pack.pack.catalog.sequence.get(seq_idx as usize)?;
    let points = if variant_idx < 0 {
        &seq.correspondence_points
    } else {
        &seq.tempo_variants
            .get(variant_idx as usize)?
            .correspondence_points
    };
    points.get(point_idx as usize)
}

/// Writes correspondence point `point_idx` of sequence `seq_idx` to
/// `score_tick` and `hd_sample_pos` (native samples of its asset). False if
/// any index is out of range or a pointer is NULL.
///
/// # Safety
///
/// `pack`, `score_tick` and `hd_sample_pos` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_sequence_correspondence_at(
    pack: *const AytherAudioPack,
    seq_idx: u32,
    point_idx: u32,
    score_tick: *mut u64,
    hd_sample_pos: *mut u64,
) -> bool {
    // SAFETY: Caller guarantees valid pointers.
    unsafe {
        ayther_audio_pack_sequence_tempo_variant_correspondence_at(
            pack,
            seq_idx,
            -1,
            point_idx,
            score_tick,
            hd_sample_pos,
        )
    }
}

/// C-ABI summary of a tempo variant of a sequence (RF-2.5).
#[repr(C)]
pub struct AytherAudioPackTempoVariantInfo {
    /// Variant identifier.
    pub id: [c_char; 128],
    /// HD asset path of the variant recording.
    pub hd_asset_path: [c_char; 256],
    /// Game ticks per score tick, as `ratio_num / ratio_den`.
    pub ratio_num: u32,
    /// See `ratio_num`.
    pub ratio_den: u32,
    /// Number of correspondence points of the variant recording.
    pub correspondence_count: u32,
    /// Reserved alignment bytes.
    pub _pad: u32,
}

/// Fills `out` with tempo variant `variant_idx` of sequence `seq_idx`.
///
/// # Safety
///
/// `pack` and `out` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_sequence_tempo_variant_at(
    pack: *const AytherAudioPack,
    seq_idx: u32,
    variant_idx: u32,
    out: *mut AytherAudioPackTempoVariantInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(var) = p
        .pack
        .catalog
        .sequence
        .get(seq_idx as usize)
        .and_then(|s| s.tempo_variants.get(variant_idx as usize))
    else {
        return false;
    };
    let mut info = AytherAudioPackTempoVariantInfo {
        id: [0; 128],
        hd_asset_path: [0; 256],
        ratio_num: var.ratio_num,
        ratio_den: var.ratio_den,
        correspondence_count: var.correspondence_points.len() as u32,
        _pad: 0,
    };
    write_fixed_str(&mut info.id, &var.id);
    write_fixed_str(&mut info.hd_asset_path, &var.hd_asset_path);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// Writes correspondence point `point_idx` of tempo variant `variant_idx` of
/// sequence `seq_idx` (the sequence's own points when `variant_idx < 0`).
///
/// # Safety
///
/// `pack`, `score_tick` and `hd_sample_pos` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_sequence_tempo_variant_correspondence_at(
    pack: *const AytherAudioPack,
    seq_idx: u32,
    variant_idx: i32,
    point_idx: u32,
    score_tick: *mut u64,
    hd_sample_pos: *mut u64,
) -> bool {
    if pack.is_null() || score_tick.is_null() || hd_sample_pos.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(pt) = correspondence_of(p, seq_idx, variant_idx, point_idx) else {
        return false;
    };
    // SAFETY: both outputs are non-null.
    unsafe {
        *score_tick = pt.score_tick;
        *hd_sample_pos = pt.hd_sample_pos;
    }
    true
}

/// Returns the number of scores in `pack`.
///
/// # Safety
///
/// `pack` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_count(pack: *const AytherAudioPack) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    unsafe { (*pack).pack.scores.len() as u32 }
}

/// Fills `out` with score `idx`.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_at(
    pack: *const AytherAudioPack,
    idx: u32,
    out: *mut AytherAudioPackScoreInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(score) = p.pack.scores.get(idx as usize) else {
        return false;
    };
    let (has_loop, le, ls, lend) = match score.loop_region {
        Some(lp) => (
            1u8,
            lp.entry_segment_id,
            lp.loop_start_segment_id,
            lp.loop_end_segment_id,
        ),
        None => (0u8, 0, 0, 0),
    };
    let mut info = AytherAudioPackScoreInfo {
        id: [0; 128],
        capture_fps_num: score.capture_fps_num,
        capture_fps_den: score.capture_fps_den,
        note_count: score.notes.len() as u32,
        segment_count: score.segments.len() as u32,
        traversal_count: score.traversals.len() as u32,
        loop_entry_segment_id: le,
        loop_start_segment_id: ls,
        loop_end_segment_id: lend,
        has_loop,
        _pad: [0; 3],
    };
    write_fixed_str(&mut info.id, &score.id);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// Fills `out` with note `note_idx` of score `score_idx`.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_note_at(
    pack: *const AytherAudioPack,
    score_idx: u32,
    note_idx: u32,
    out: *mut AytherAudioPackNoteInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(note) = p
        .pack
        .scores
        .get(score_idx as usize)
        .and_then(|s| s.notes.get(note_idx as usize))
    else {
        return false;
    };
    // SAFETY: `out` is non-null.
    unsafe {
        *out = AytherAudioPackNoteInfo {
            signature: note.signature,
            instrument: note.instrument,
            start_tick: note.start_tick,
            end_tick: note.end_tick,
            part_id: note.part_id,
            intensity_eighth_db: note.intensity_eighth_db,
            chip: note.chip,
            channel: note.channel,
            channel_type: note.channel_type as u8,
            match_rule: note.match_rule as u8,
            pitch: note.pitch,
            variant_count: note.variants.len() as u8,
        };
    }
    true
}

/// Fills `out` with variant `variant_idx` of note `note_idx` in score `score_idx`.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_note_variant_at(
    pack: *const AytherAudioPack,
    score_idx: u32,
    note_idx: u32,
    variant_idx: u32,
    out: *mut AytherAudioPackNoteVariantInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(var) = p
        .pack
        .scores
        .get(score_idx as usize)
        .and_then(|s| s.notes.get(note_idx as usize))
        .and_then(|n| n.variants.get(variant_idx as usize))
    else {
        return false;
    };
    // SAFETY: `out` is non-null.
    unsafe {
        *out = AytherAudioPackNoteVariantInfo {
            signature: var.signature,
            instrument: var.instrument,
            pitch: var.pitch,
            match_rule: var.match_rule as u8,
            _pad: [0; 6],
        };
    }
    true
}

/// Fills `out` with segment `seg_idx` of score `score_idx`.
///
/// # Safety
///
/// `pack` and `out` must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_segment_at(
    pack: *const AytherAudioPack,
    score_idx: u32,
    seg_idx: u32,
    out: *mut AytherAudioPackSegmentInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(seg) = p
        .pack
        .scores
        .get(score_idx as usize)
        .and_then(|s| s.segments.get(seg_idx as usize))
    else {
        return false;
    };
    let mut info = AytherAudioPackSegmentInfo {
        id: seg.id,
        _pad: 0,
        start_tick: seg.start_tick,
        end_tick: seg.end_tick,
        name: [0; 128],
    };
    write_fixed_str(&mut info.name, &seg.name);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// Writes traversal `trav_idx` of score `score_idx` into `out_seg_ids` (up to `cap`)
/// and returns total segment count in the traversal.
///
/// # Safety
///
/// `pack`, `out_trav_id`, and `out_seg_ids` must be valid when non-null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_traversal_at(
    pack: *const AytherAudioPack,
    score_idx: u32,
    trav_idx: u32,
    out_trav_id: *mut u32,
    out_seg_ids: *mut u32,
    cap: u32,
) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees valid pointer.
    let p = unsafe { &*pack };
    let Some(trav) = p
        .pack
        .scores
        .get(score_idx as usize)
        .and_then(|s| s.traversals.get(trav_idx as usize))
    else {
        return 0;
    };
    if !out_trav_id.is_null() {
        // SAFETY: `out_trav_id` is non-null.
        unsafe { *out_trav_id = trav.id };
    }
    let total = trav.segment_ids.len() as u32;
    if !out_seg_ids.is_null() && cap > 0 {
        let n = (cap as usize).min(trav.segment_ids.len());
        // SAFETY: Caller guarantees `out_seg_ids` has capacity `cap`.
        unsafe {
            std::ptr::copy_nonoverlapping(trav.segment_ids.as_ptr(), out_seg_ids, n);
        }
    }
    total
}

/// C-ABI summary of an alternative of a piece (RF-10, D-30).
#[repr(C)]
pub struct AytherAudioPackAlternativeInfo {
    /// Alternative identifier.
    pub id: [c_char; 128],
    /// Sequence the alternative plays.
    pub sequence_id: [c_char; 128],
    /// Number of conditions.
    pub condition_count: u32,
    /// Padding.
    pub _pad: u32,
}

/// C-ABI summary of a SoundFont assignment (RF-12 of spec 013).
#[repr(C)]
pub struct AytherAudioPackSoundFontInfo {
    /// Entry identifier.
    pub id: [c_char; 128],
    /// Instrument the preset plays for.
    pub instrument_hash: u64,
    /// Bank.
    pub bank: u16,
    /// Preset.
    pub preset: u16,
    /// Gain in eighths of a dB.
    pub gain_eighth_db: i16,
    /// Lane.
    pub lane: u8,
    /// Padding.
    pub _pad: u8,
}

fn write_condition(
    cond: &crate::audio_pack::types::Condition,
    out_expr: *mut c_char,
    cap: usize,
    out_weight: *mut u8,
) -> usize {
    if !out_weight.is_null() {
        // SAFETY: `out_weight` is non-null; the caller guarantees it is valid.
        unsafe { *out_weight = cond.weight };
    }
    copy_cstr_buf(out_expr, cap, &cond.expression);
    cond.expression.len()
}

/// Fills `out` with alternative `alt_idx` of piece `piece_idx`.
///
/// # Safety
///
/// `pack` and `out` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_piece_alternative_at(
    pack: *const AytherAudioPack,
    piece_idx: u32,
    alt_idx: u32,
    out: *mut AytherAudioPackAlternativeInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(alt) = p
        .pack
        .catalog
        .piece
        .get(piece_idx as usize)
        .and_then(|pc| pc.alternatives.get(alt_idx as usize))
    else {
        return false;
    };
    let mut info = AytherAudioPackAlternativeInfo {
        id: [0; 128],
        sequence_id: [0; 128],
        condition_count: alt.conditions.len() as u32,
        _pad: 0,
    };
    write_fixed_str(&mut info.id, &alt.id);
    write_fixed_str(&mut info.sequence_id, &alt.sequence_id);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// Condition `cond_idx` of alternative `alt_idx` of piece `piece_idx`: the
/// expression goes to `out_expr` (NUL-terminated, up to `cap`) and the weight
/// to `out_weight`. Returns the expression's byte length (grow and retry if
/// it is `cap` or more), or 0 when there is no such condition.
///
/// # Safety
///
/// `pack`, `out_expr` (for `cap` bytes) and `out_weight` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_piece_alternative_condition_at(
    pack: *const AytherAudioPack,
    piece_idx: u32,
    alt_idx: u32,
    cond_idx: u32,
    out_expr: *mut c_char,
    cap: usize,
    out_weight: *mut u8,
) -> usize {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees a valid pointer.
    let p = unsafe { &*pack };
    p.pack
        .catalog
        .piece
        .get(piece_idx as usize)
        .and_then(|pc| pc.alternatives.get(alt_idx as usize))
        .and_then(|a| a.conditions.get(cond_idx as usize))
        .map_or(0, |c| write_condition(c, out_expr, cap, out_weight))
}

/// Condition `cond_idx` of sequence `seq_idx`, as
/// `ayther_audio_pack_piece_alternative_condition_at`.
///
/// # Safety
///
/// `pack`, `out_expr` (for `cap` bytes) and `out_weight` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_sequence_condition_at(
    pack: *const AytherAudioPack,
    seq_idx: u32,
    cond_idx: u32,
    out_expr: *mut c_char,
    cap: usize,
    out_weight: *mut u8,
) -> usize {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees a valid pointer.
    let p = unsafe { &*pack };
    p.pack
        .catalog
        .sequence
        .get(seq_idx as usize)
        .and_then(|s| s.conditions.get(cond_idx as usize))
        .map_or(0, |c| write_condition(c, out_expr, cap, out_weight))
}

/// Number of SoundFont assignments in `pack`.
///
/// # Safety
///
/// `pack` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_soundfont_count(pack: *const AytherAudioPack) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees a valid pointer.
    unsafe { (*pack).pack.catalog.soundfont.len() as u32 }
}

/// Fills `out` with SoundFont assignment `idx`.
///
/// # Safety
///
/// `pack` and `out` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_soundfont_at(
    pack: *const AytherAudioPack,
    idx: u32,
    out: *mut AytherAudioPackSoundFontInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(sf) = p.pack.catalog.soundfont.get(idx as usize) else {
        return false;
    };
    let mut info = AytherAudioPackSoundFontInfo {
        id: [0; 128],
        instrument_hash: sf.instrument_hash,
        bank: sf.bank,
        preset: sf.preset,
        gain_eighth_db: sf.gain_eighth_db,
        lane: sf.lane as u8,
        _pad: 0,
    };
    write_fixed_str(&mut info.id, &sf.id);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// C-ABI summary of a lane of `[ext.order]` (D-33 of spec 013).
#[repr(C)]
pub struct AytherAudioPackOrderLaneInfo {
    /// Authored piece the lane belongs to.
    pub piece_id: [c_char; 128],
    /// Place of the lane in its piece; 0 holds the sections.
    pub lane: u32,
    /// Blocks, in the order they play.
    pub block_count: u32,
    /// First block that repeats.
    pub repeat_first: u32,
    /// Last block that repeats.
    pub repeat_last: u32,
    /// 1 if part of the lane repeats.
    pub has_repeat: u8,
    /// Padding.
    pub _pad: [u8; 3],
}

fn order_lanes(
    pack: &AytherAudioPack,
) -> impl Iterator<Item = (&str, usize, &crate::audio_pack::types::OrderLane)> {
    pack.pack
        .catalog
        .ext
        .order
        .iter()
        .flat_map(|o| o.piece.iter())
        .flat_map(|p| {
            p.lanes
                .iter()
                .enumerate()
                .map(|(i, l)| (p.id.as_str(), i, l))
        })
}

/// Lanes of every piece in `[ext.order]`; 0 without it.
///
/// # Safety
///
/// `pack` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_order_lane_count(pack: *const AytherAudioPack) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees a valid pointer.
    order_lanes(unsafe { &*pack }).count() as u32
}

/// Fills `out` with lane `idx` of `[ext.order]`. The lanes of a piece go
/// together and in order.
///
/// # Safety
///
/// `pack` and `out` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_order_lane_at(
    pack: *const AytherAudioPack,
    idx: u32,
    out: *mut AytherAudioPackOrderLaneInfo,
) -> bool {
    if pack.is_null() || out.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some((piece_id, place, lane)) = order_lanes(p).nth(idx as usize) else {
        return false;
    };
    let [first, last] = lane.repeat.unwrap_or_default();
    let mut info = AytherAudioPackOrderLaneInfo {
        piece_id: [0; 128],
        lane: place as u32,
        block_count: lane.sequences.len() as u32,
        repeat_first: first,
        repeat_last: last,
        has_repeat: u8::from(lane.repeat.is_some()),
        _pad: [0; 3],
    };
    write_fixed_str(&mut info.piece_id, piece_id);
    // SAFETY: `out` is non-null.
    unsafe { *out = info };
    true
}

/// Sequence of block `block_idx` of lane `lane_idx`: its id goes to `out`
/// (NUL-terminated, up to `cap`). Returns its byte length, or 0 when there is
/// no such block.
///
/// # Safety
///
/// `pack` must be NULL or valid; `out` must be NULL or have `cap` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_order_block_at(
    pack: *const AytherAudioPack,
    lane_idx: u32,
    block_idx: u32,
    out: *mut c_char,
    cap: usize,
) -> usize {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees a valid pointer.
    let p = unsafe { &*pack };
    let Some(id) = order_lanes(p)
        .nth(lane_idx as usize)
        .and_then(|(_, _, l)| l.sequences.get(block_idx as usize))
    else {
        return 0;
    };
    copy_cstr_buf(out, cap, id);
    id.len()
}

/// Number of intensity changes of note `note_idx` of score `score_idx`.
///
/// # Safety
///
/// `pack` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_note_intensity_change_count(
    pack: *const AytherAudioPack,
    score_idx: u32,
    note_idx: u32,
) -> u32 {
    if pack.is_null() {
        return 0;
    }
    // SAFETY: Caller guarantees a valid pointer.
    let p = unsafe { &*pack };
    p.pack
        .scores
        .get(score_idx as usize)
        .and_then(|s| s.notes.get(note_idx as usize))
        .map_or(0, |n| n.intensity_changes.len() as u32)
}

/// Intensity change `change_idx` of note `note_idx` of score `score_idx`.
///
/// # Safety
///
/// `pack`, `tick` and `intensity_eighth_db` must be NULL or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_audio_pack_score_note_intensity_change_at(
    pack: *const AytherAudioPack,
    score_idx: u32,
    note_idx: u32,
    change_idx: u32,
    tick: *mut u64,
    intensity_eighth_db: *mut i16,
) -> bool {
    if pack.is_null() || tick.is_null() || intensity_eighth_db.is_null() {
        return false;
    }
    // SAFETY: Caller guarantees valid pointers.
    let p = unsafe { &*pack };
    let Some(ch) = p
        .pack
        .scores
        .get(score_idx as usize)
        .and_then(|s| s.notes.get(note_idx as usize))
        .and_then(|n| n.intensity_changes.get(change_idx as usize))
    else {
        return false;
    };
    // SAFETY: both outputs are non-null.
    unsafe {
        *tick = ch.tick;
        *intensity_eighth_db = ch.intensity_eighth_db;
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::audio_pack::types::{
        AudioCatalog, AudioPack, ChannelType, Condition, CorrespondencePoint, EffectsLaneConfig,
        FormatHeader, LaneKind, LanesConfig, MatchRule, NoVariantPolicy, NoteVariant, Part, Piece,
        Score, ScoreLoop, ScoreNote, ScoreSegment, ScoreTraversal, Sequence, TempoVariant,
    };
    use crate::audio_pack::writer::write_audio_pack;
    use std::ffi::CString;

    fn mini_ffi_pack() -> AudioPack {
        AudioPack {
            catalog: AudioCatalog {
                format: FormatHeader {
                    version_major: 2,
                    version_minor: 0,
                    fingerprint_contract: crate::audio_pack::ENGINE_FINGERPRINT_CONTRACT.to_owned(),
                    content_identity: "mini-ffi".to_owned(),
                },
                lanes: LanesConfig {
                    effects: EffectsLaneConfig {
                        max_simultaneous: 8,
                    },
                },
                piece: vec![Piece {
                    id: "p1".to_owned(),
                    score_id: "s1".to_owned(),
                    lane: LaneKind::MainMusic,
                    priority: 5,
                    no_variant: NoVariantPolicy::HdUnsynced,
                    crossfade_ms: 100,
                    parts: vec![Part {
                        id: 1,
                        name: "lead".to_owned(),
                        fixed: true,
                        independent: false,
                    }],
                    alternatives: vec![],
                }],
                sequence: vec![Sequence {
                    id: "seq1".to_owned(),
                    piece_id: Some("p1".to_owned()),
                    part_id: None,
                    score_id: "s1".to_owned(),
                    hd_asset_path: "audio/p1.ogg".to_owned(),
                    entry_point_samples: 0,
                    fade_in_ms: 0,
                    fade_out_ms: 0,
                    volume_eighth_db: 0,
                    fixed: true,
                    independent: false,
                    no_variant: NoVariantPolicy::HdUnsynced,
                    conditions: vec![Condition {
                        expression: "hp > 0".to_owned(),
                        weight: 1,
                    }],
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
                    tempo_variants: vec![TempoVariant {
                        id: "fast".to_owned(),
                        hd_asset_path: "audio/p1_fast.ogg".to_owned(),
                        ratio_num: 110,
                        ratio_den: 100,
                        correspondence_points: vec![CorrespondencePoint {
                            score_tick: 0,
                            hd_sample_pos: 7,
                        }],
                    }],
                }],
                soundfont: vec![],
                ext: crate::audio_pack::types::CatalogExtensions::default(),
            },
            scores: vec![Score {
                id: "s1".to_owned(),
                capture_fps_num: 60,
                capture_fps_den: 1,
                notes: vec![ScoreNote {
                    signature: 0x1234,
                    instrument: 0x5678,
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
                    variants: vec![NoteVariant {
                        signature: 0x9ABC,
                        instrument: 0x5678,
                        pitch: 60,
                        match_rule: MatchRule::InstrumentAndPitch,
                    }],
                }],
                segments: vec![ScoreSegment {
                    id: 1,
                    name: "intro".to_owned(),
                    start_tick: 0,
                    end_tick: 100,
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
        }
    }

    #[test]
    fn ffi_open_error_paths_and_locales() {
        let mut err_code = [0 as c_char; 64];
        let mut err_msg = [0 as c_char; 256];
        let es_locale = CString::new("es").unwrap();

        // Null catalog + empty scores -> error written in Spanish
        // SAFETY: Output buffers are valid for their declared capacities.
        let p = unsafe {
            ayther_audio_pack_open(
                std::ptr::null(),
                false,
                std::ptr::null(),
                0,
                es_locale.as_ptr(),
                err_code.as_mut_ptr(),
                err_code.len(),
                err_msg.as_mut_ptr(),
                err_msg.len(),
            )
        };
        assert!(p.is_null());
        let code = unsafe { CStr::from_ptr(err_code.as_ptr()) }
            .to_str()
            .unwrap();
        assert!(!code.is_empty());

        // Invalid UTF-8 catalog
        let bad_utf8: [u8; 3] = [0xFF, 0xFE, 0x00];
        let p = unsafe {
            ayther_audio_pack_open(
                bad_utf8.as_ptr().cast::<c_char>(),
                false,
                std::ptr::null(),
                0,
                std::ptr::null(),
                err_code.as_mut_ptr(),
                err_code.len(),
                err_msg.as_mut_ptr(),
                err_msg.len(),
            )
        };
        assert!(p.is_null());
        assert_eq!(
            unsafe { CStr::from_ptr(err_code.as_ptr()) }
                .to_str()
                .unwrap(),
            "CATALOG_PARSE_ERROR"
        );

        // Legacy audio_events rejected
        let empty_cat = CString::new("").unwrap();
        let p = unsafe {
            ayther_audio_pack_open(
                empty_cat.as_ptr(),
                true,
                std::ptr::null(),
                0,
                std::ptr::null(),
                err_code.as_mut_ptr(),
                err_code.len(),
                err_msg.as_mut_ptr(),
                err_msg.len(),
            )
        };
        assert!(p.is_null());

        // Valid catalog + invalid scores_bin
        let pack = mini_ffi_pack();
        let serialized = write_audio_pack(&pack).unwrap();
        let cat_c = CString::new(serialized.catalog_toml.as_str()).unwrap();
        let bad_scores = [0u8; 4];
        let p = unsafe {
            ayther_audio_pack_open(
                cat_c.as_ptr(),
                false,
                bad_scores.as_ptr(),
                bad_scores.len(),
                std::ptr::null(),
                err_code.as_mut_ptr(),
                err_code.len(),
                err_msg.as_mut_ptr(),
                err_msg.len(),
            )
        };
        assert!(p.is_null());

        // Valid catalog + empty scores -> validate_pack failure
        let mut pack_bad_ref = pack.clone();
        pack_bad_ref.catalog.piece[0].score_id = "missing_score".to_string();
        let ser_bad = write_audio_pack(&pack_bad_ref).unwrap();
        let cat_bad_c = CString::new(ser_bad.catalog_toml.as_str()).unwrap();
        let p = unsafe {
            ayther_audio_pack_open(
                cat_bad_c.as_ptr(),
                false,
                ser_bad.scores_bin.as_ptr(),
                ser_bad.scores_bin.len(),
                std::ptr::null(),
                err_code.as_mut_ptr(),
                err_code.len(),
                err_msg.as_mut_ptr(),
                err_msg.len(),
            )
        };
        assert!(p.is_null());
    }

    #[test]
    fn ffi_full_pack_inspection_and_null_guards() {
        let pack = mini_ffi_pack();
        let serialized = write_audio_pack(&pack).unwrap();
        let cat_c = CString::new(serialized.catalog_toml.as_str()).unwrap();
        let mut err_code = [0 as c_char; 64];
        let mut err_msg = [0 as c_char; 256];

        // Null guards for all accessors
        unsafe {
            ayther_audio_pack_free(std::ptr::null_mut());
            assert_eq!(ayther_audio_pack_warning_count(std::ptr::null()), 0);
            assert_eq!(
                ayther_audio_pack_warning_at(std::ptr::null(), 0, std::ptr::null_mut(), 0),
                0
            );
            assert_eq!(ayther_audio_pack_effects_limit(std::ptr::null()), 0);
            assert_eq!(
                ayther_audio_pack_content_identity(std::ptr::null(), std::ptr::null_mut(), 0),
                0
            );
            assert_eq!(
                ayther_audio_pack_export_catalog_toml(std::ptr::null(), std::ptr::null_mut(), 0),
                0
            );
            assert_eq!(ayther_audio_pack_piece_count(std::ptr::null()), 0);
            assert!(!ayther_audio_pack_piece_at(
                std::ptr::null(),
                0,
                std::ptr::null_mut()
            ));
            assert!(!ayther_audio_pack_piece_part_at(
                std::ptr::null(),
                0,
                0,
                std::ptr::null_mut()
            ));
            assert_eq!(ayther_audio_pack_sequence_count(std::ptr::null()), 0);
            assert!(!ayther_audio_pack_sequence_at(
                std::ptr::null(),
                0,
                std::ptr::null_mut()
            ));
            assert_eq!(ayther_audio_pack_score_count(std::ptr::null()), 0);
            assert!(!ayther_audio_pack_score_at(
                std::ptr::null(),
                0,
                std::ptr::null_mut()
            ));
            assert!(!ayther_audio_pack_score_note_at(
                std::ptr::null(),
                0,
                0,
                std::ptr::null_mut()
            ));
            assert!(!ayther_audio_pack_score_note_variant_at(
                std::ptr::null(),
                0,
                0,
                0,
                std::ptr::null_mut()
            ));
            assert!(!ayther_audio_pack_score_segment_at(
                std::ptr::null(),
                0,
                0,
                std::ptr::null_mut()
            ));
            assert_eq!(
                ayther_audio_pack_score_traversal_at(
                    std::ptr::null(),
                    0,
                    0,
                    std::ptr::null_mut(),
                    std::ptr::null_mut(),
                    0
                ),
                0
            );
        }

        // Open valid RNF-3 pack
        let handle = unsafe {
            ayther_audio_pack_open(
                cat_c.as_ptr(),
                false,
                serialized.scores_bin.as_ptr(),
                serialized.scores_bin.len(),
                std::ptr::null(),
                err_code.as_mut_ptr(),
                err_code.len(),
                err_msg.as_mut_ptr(),
                err_msg.len(),
            )
        };
        assert!(
            !handle.is_null(),
            "open failed: {} - {}",
            unsafe { CStr::from_ptr(err_code.as_ptr()) }.to_string_lossy(),
            unsafe { CStr::from_ptr(err_msg.as_ptr()) }.to_string_lossy()
        );

        unsafe {
            let warn_cnt = ayther_audio_pack_warning_count(handle);
            let mut warn_buf = [0 as c_char; 256];
            let _ = ayther_audio_pack_warning_at(handle, warn_cnt + 1, warn_buf.as_mut_ptr(), 256);

            assert!(ayther_audio_pack_effects_limit(handle) > 0);
            let mut id_buf = [0 as c_char; 128];
            assert!(ayther_audio_pack_content_identity(handle, id_buf.as_mut_ptr(), 128) > 0);
            assert_eq!(
                ayther_audio_pack_content_identity(handle, id_buf.as_mut_ptr(), 0),
                0
            );

            let toml_len = ayther_audio_pack_export_catalog_toml(handle, std::ptr::null_mut(), 0);
            assert!(toml_len > 0);
            let mut toml_buf = vec![0 as c_char; toml_len + 1];
            assert_eq!(
                ayther_audio_pack_export_catalog_toml(
                    handle,
                    toml_buf.as_mut_ptr(),
                    toml_buf.len()
                ),
                toml_len
            );

            let piece_cnt = ayther_audio_pack_piece_count(handle);
            assert!(piece_cnt > 0);
            let mut piece_info = std::mem::MaybeUninit::<AytherAudioPackPieceInfo>::zeroed();
            assert!(ayther_audio_pack_piece_at(
                handle,
                0,
                piece_info.as_mut_ptr()
            ));
            assert!(!ayther_audio_pack_piece_at(
                handle,
                piece_cnt + 1,
                piece_info.as_mut_ptr()
            ));

            let mut part_info = std::mem::MaybeUninit::<AytherAudioPackPartInfo>::zeroed();
            assert!(ayther_audio_pack_piece_part_at(
                handle,
                0,
                0,
                part_info.as_mut_ptr()
            ));
            assert!(!ayther_audio_pack_piece_part_at(
                handle,
                0,
                9999,
                part_info.as_mut_ptr()
            ));

            let seq_cnt = ayther_audio_pack_sequence_count(handle);
            assert!(seq_cnt > 0);
            let mut seq_info = std::mem::MaybeUninit::<AytherAudioPackSequenceInfo>::zeroed();
            assert!(ayther_audio_pack_sequence_at(
                handle,
                0,
                seq_info.as_mut_ptr()
            ));
            assert!(!ayther_audio_pack_sequence_at(
                handle,
                seq_cnt + 1,
                seq_info.as_mut_ptr()
            ));

            // Correspondence points and tempo variants (spec 015, D-8).
            let (mut tick, mut pos) = (0u64, 0u64);
            assert!(ayther_audio_pack_sequence_correspondence_at(
                handle, 0, 1, &mut tick, &mut pos
            ));
            assert_eq!((tick, pos), (100, 44100));
            assert!(!ayther_audio_pack_sequence_correspondence_at(
                handle, 0, 2, &mut tick, &mut pos
            ));
            assert!(!ayther_audio_pack_sequence_correspondence_at(
                handle,
                0,
                0,
                std::ptr::null_mut(),
                &mut pos
            ));
            let mut var = std::mem::MaybeUninit::<AytherAudioPackTempoVariantInfo>::zeroed();
            assert!(ayther_audio_pack_sequence_tempo_variant_at(
                handle,
                0,
                0,
                var.as_mut_ptr()
            ));
            let var = var.assume_init();
            assert_eq!((var.ratio_num, var.ratio_den), (110, 100));
            assert_eq!(var.correspondence_count, 1);
            assert_eq!(
                CStr::from_ptr(var.hd_asset_path.as_ptr()).to_str().unwrap(),
                "audio/p1_fast.ogg"
            );
            let mut var2 = std::mem::MaybeUninit::<AytherAudioPackTempoVariantInfo>::zeroed();
            assert!(!ayther_audio_pack_sequence_tempo_variant_at(
                handle,
                0,
                1,
                var2.as_mut_ptr()
            ));
            assert!(!ayther_audio_pack_sequence_tempo_variant_at(
                handle,
                0,
                0,
                std::ptr::null_mut()
            ));
            assert!(ayther_audio_pack_sequence_tempo_variant_correspondence_at(
                handle, 0, 0, 0, &mut tick, &mut pos
            ));
            assert_eq!((tick, pos), (0, 7));
            assert!(!ayther_audio_pack_sequence_tempo_variant_correspondence_at(
                handle, 0, 3, 0, &mut tick, &mut pos
            ));

            let score_cnt = ayther_audio_pack_score_count(handle);
            assert!(score_cnt > 0);
            let mut score_info = std::mem::MaybeUninit::<AytherAudioPackScoreInfo>::zeroed();
            assert!(ayther_audio_pack_score_at(
                handle,
                0,
                score_info.as_mut_ptr()
            ));
            assert!(!ayther_audio_pack_score_at(
                handle,
                score_cnt + 1,
                score_info.as_mut_ptr()
            ));

            let mut note_info = std::mem::MaybeUninit::<AytherAudioPackNoteInfo>::zeroed();
            assert!(ayther_audio_pack_score_note_at(
                handle,
                0,
                0,
                note_info.as_mut_ptr()
            ));
            assert!(!ayther_audio_pack_score_note_at(
                handle,
                0,
                999_999,
                note_info.as_mut_ptr()
            ));

            let mut var_info = std::mem::MaybeUninit::<AytherAudioPackNoteVariantInfo>::zeroed();
            let _ = ayther_audio_pack_score_note_variant_at(handle, 0, 0, 0, var_info.as_mut_ptr());
            assert!(!ayther_audio_pack_score_note_variant_at(
                handle,
                0,
                0,
                9999,
                var_info.as_mut_ptr()
            ));

            let mut seg_info = std::mem::MaybeUninit::<AytherAudioPackSegmentInfo>::zeroed();
            assert!(ayther_audio_pack_score_segment_at(
                handle,
                0,
                0,
                seg_info.as_mut_ptr()
            ));
            assert!(!ayther_audio_pack_score_segment_at(
                handle,
                0,
                9999,
                seg_info.as_mut_ptr()
            ));

            let mut trav_id = 0u32;
            let mut seg_ids = [0u32; 16];
            let seg_len = ayther_audio_pack_score_traversal_at(
                handle,
                0,
                0,
                &mut trav_id,
                seg_ids.as_mut_ptr(),
                16,
            );
            assert!(seg_len > 0);
            assert_eq!(
                ayther_audio_pack_score_traversal_at(
                    handle,
                    0,
                    9999,
                    &mut trav_id,
                    seg_ids.as_mut_ptr(),
                    16
                ),
                0
            );

            ayther_audio_pack_free(handle);
        }
    }
}
