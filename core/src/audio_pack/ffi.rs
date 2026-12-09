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
    /// Reserved alignment bytes.
    pub _pad: [u8; 3],
    /// Number of conditions.
    pub condition_count: u32,
    /// Number of correspondence points.
    pub correspondence_count: u32,
    /// Number of tempo variants.
    pub tempo_variant_count: u32,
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
        _pad: [0; 3],
        condition_count: seq.conditions.len() as u32,
        correspondence_count: seq.correspondence_points.len() as u32,
        tempo_variant_count: seq.tempo_variants.len() as u32,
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
