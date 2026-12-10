//! Binary reader and writer for `audio/scores.bin` (T-1.06, T-1.07).
//!
//! Layout:
//! - Header (16 bytes + 4-byte CRC32C):
//!   - `magic`: `[u8; 4]` = `b"AYSC"`
//!   - `version_major`: `u16` (2)
//!   - `version_minor`: `u16` (0)
//!   - `score_count`: `u32`
//!   - `flags`: `u32` (0)
//!   - `header_crc32c`: `u32`
//! - Score directory table (`score_count` entries + 4-byte CRC32C):
//!   - `id_len: u16`, `id_bytes: [u8; id_len]`, `capture_fps_num: u32`,
//!     `capture_fps_den: u32`, `block_count: u16`, `payload_offset: u64`,
//!     `payload_len: u32`
//! - Score blocks (each block has 6-byte header + payload + 4-byte CRC32C):
//!   - `block_type: u8` (`1`=notes, `2`=segments, `3`=traversals, `4`=loop)
//!   - `flags: u8` (bit 0 = required)
//!   - `payload_len: u32`
//!   - `payload: [u8; payload_len]`
//!   - `block_crc32c: u32` (over `block_type`, `flags`, `payload_len`, `payload`)

use super::crc32c::crc32c;
use super::types::{
    AUDIO_PACK_FORMAT_MAJOR, AUDIO_PACK_FORMAT_MINOR, AudioPackError, ChannelType, IntensityChange,
    MAX_ENTRIES_PER_PACK, MAX_NOTE_VARIANTS_PER_NOTE, MAX_NOTES_PER_PACK, MAX_NOTES_PER_SCORE,
    MAX_SEGMENTS_PER_SCORE, MAX_TRAVERSALS_PER_SCORE, MatchRule, NoteVariant, Score, ScoreLoop,
    ScoreNote, ScoreSegment, ScoreTraversal,
};

const MAGIC: [u8; 4] = *b"AYSC";
const HEADER_BODY_LEN: usize = 16;
const HEADER_TOTAL_LEN: usize = 20;
const BLOCK_HEADER_LEN: usize = 6;
const BLOCK_CRC_LEN: usize = 4;

const BLOCK_NOTES: u8 = 0x01;
const BLOCK_SEGMENTS: u8 = 0x02;
const BLOCK_TRAVERSALS: u8 = 0x03;
const BLOCK_LOOP: u8 = 0x04;

const BLOCK_FLAG_REQUIRED: u8 = 0x01;

// Minimum serialized byte sizes used to guard allocations before reserving memory.
const MIN_DIR_ENTRY_LEN: usize = 2 + 4 + 4 + 2 + 8 + 4; // 24 bytes
const MIN_NOTE_LEN: usize = 8 + 8 + 1 + 1 + 1 + 1 + 1 + 2 + 8 + 8 + 4 + 2 + 1; // 46 bytes
const MIN_SEGMENT_LEN: usize = 4 + 2 + 8 + 8; // 22 bytes
const MIN_TRAVERSAL_LEN: usize = 4 + 2; // 6 bytes
const MIN_VARIANT_LEN: usize = 8 + 8 + 1 + 1; // 18 bytes
const MIN_INTENSITY_CHANGE_LEN: usize = 8 + 2; // 10 bytes

struct Cursor<'a> {
    bytes: &'a [u8],
    pos: usize,
}

impl<'a> Cursor<'a> {
    fn new(bytes: &'a [u8]) -> Self {
        Self { bytes, pos: 0 }
    }

    fn remaining(&self) -> usize {
        self.bytes.len().saturating_sub(self.pos)
    }

    fn read_exact(&mut self, len: usize) -> Result<&'a [u8], AudioPackError> {
        if self.remaining() < len {
            return Err(AudioPackError::new(
                "SCORES_TRUNCATED",
                format!(
                    "unexpected end of scores.bin at offset {}: need {} bytes, have {}",
                    self.pos,
                    len,
                    self.remaining()
                ),
            ));
        }
        let slice = &self.bytes[self.pos..self.pos + len];
        self.pos += len;
        Ok(slice)
    }

    fn read_u8(&mut self) -> Result<u8, AudioPackError> {
        Ok(self.read_exact(1)?[0])
    }

    fn read_u16(&mut self) -> Result<u16, AudioPackError> {
        let b = self.read_exact(2)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }

    fn read_i16(&mut self) -> Result<i16, AudioPackError> {
        let b = self.read_exact(2)?;
        Ok(i16::from_le_bytes([b[0], b[1]]))
    }

    fn read_u32(&mut self) -> Result<u32, AudioPackError> {
        let b = self.read_exact(4)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    fn read_u64(&mut self) -> Result<u64, AudioPackError> {
        let b = self.read_exact(8)?;
        Ok(u64::from_le_bytes([
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        ]))
    }

    fn read_string(&mut self) -> Result<String, AudioPackError> {
        let len = self.read_u16()? as usize;
        let raw = self.read_exact(len)?;
        std::str::from_utf8(raw).map(str::to_owned).map_err(|_| {
            AudioPackError::new("SCORES_INVALID_UTF8", "invalid UTF-8 string in scores.bin")
        })
    }
}

fn check_reserve(
    count: usize,
    limit: usize,
    min_item_bytes: usize,
    remaining_bytes: usize,
    limit_name: &str,
) -> Result<(), AudioPackError> {
    if count > limit {
        return Err(AudioPackError::new(
            "SCORES_LIMIT_EXCEEDED",
            format!("{limit_name} {count} exceeds maximum {limit}"),
        ));
    }
    let min_required = count.saturating_mul(min_item_bytes);
    if min_required > remaining_bytes {
        return Err(AudioPackError::new(
            "SCORES_TRUNCATED",
            format!(
                "{limit_name} declares {count} entries requiring at least {min_required} bytes, only {remaining_bytes} remain"
            ),
        ));
    }
    Ok(())
}

/// Serializes `scores` into the `audio/scores.bin` binary format with CRC32C per block.
pub fn write_scores_bin(scores: &[Score]) -> Result<Vec<u8>, AudioPackError> {
    if scores.len() > MAX_ENTRIES_PER_PACK {
        return Err(AudioPackError::new(
            "SCORES_LIMIT_EXCEEDED",
            format!(
                "score count {} exceeds maximum {}",
                scores.len(),
                MAX_ENTRIES_PER_PACK
            ),
        ));
    }

    let mut total_notes: usize = 0;
    let mut score_payloads: Vec<(Vec<u8>, u16)> = Vec::with_capacity(scores.len());

    for score in scores {
        if score.notes.len() > MAX_NOTES_PER_SCORE {
            return Err(AudioPackError::new(
                "SCORES_LIMIT_EXCEEDED",
                format!(
                    "score '{}' note count {} exceeds maximum {}",
                    score.id,
                    score.notes.len(),
                    MAX_NOTES_PER_SCORE
                ),
            ));
        }
        total_notes = total_notes.saturating_add(score.notes.len());
        if total_notes > MAX_NOTES_PER_PACK {
            return Err(AudioPackError::new(
                "SCORES_LIMIT_EXCEEDED",
                format!("pack total note count {total_notes} exceeds maximum {MAX_NOTES_PER_PACK}"),
            ));
        }
        if score.segments.len() > MAX_SEGMENTS_PER_SCORE {
            return Err(AudioPackError::new(
                "SCORES_LIMIT_EXCEEDED",
                format!(
                    "score '{}' segment count {} exceeds maximum {}",
                    score.id,
                    score.segments.len(),
                    MAX_SEGMENTS_PER_SCORE
                ),
            ));
        }
        if score.traversals.len() > MAX_TRAVERSALS_PER_SCORE {
            return Err(AudioPackError::new(
                "SCORES_LIMIT_EXCEEDED",
                format!(
                    "score '{}' traversal count {} exceeds maximum {}",
                    score.id,
                    score.traversals.len(),
                    MAX_TRAVERSALS_PER_SCORE
                ),
            ));
        }

        let mut blocks = Vec::new();
        // 1. Notes block.
        let mut notes_payload = Vec::new();
        notes_payload.extend_from_slice(&(score.notes.len() as u32).to_le_bytes());
        for note in &score.notes {
            if note.variants.len() > MAX_NOTE_VARIANTS_PER_NOTE {
                return Err(AudioPackError::new(
                    "SCORES_LIMIT_EXCEEDED",
                    format!(
                        "note variant count {} exceeds maximum {}",
                        note.variants.len(),
                        MAX_NOTE_VARIANTS_PER_NOTE
                    ),
                ));
            }
            notes_payload.extend_from_slice(&note.signature.to_le_bytes());
            notes_payload.extend_from_slice(&note.instrument.to_le_bytes());
            notes_payload.push(note.chip);
            notes_payload.push(note.channel);
            notes_payload.push(note.channel_type as u8);
            notes_payload.push(note.match_rule as u8);
            notes_payload.push(note.pitch);
            notes_payload.extend_from_slice(&note.intensity_eighth_db.to_le_bytes());
            notes_payload.extend_from_slice(&note.start_tick.to_le_bytes());
            notes_payload.extend_from_slice(&note.end_tick.to_le_bytes());
            notes_payload.extend_from_slice(&note.part_id.to_le_bytes());

            let ic_len = u16::try_from(note.intensity_changes.len()).map_err(|_| {
                AudioPackError::new(
                    "SCORES_LIMIT_EXCEEDED",
                    "intensity change count overflows u16",
                )
            })?;
            notes_payload.extend_from_slice(&ic_len.to_le_bytes());
            for ic in &note.intensity_changes {
                notes_payload.extend_from_slice(&ic.tick.to_le_bytes());
                notes_payload.extend_from_slice(&ic.intensity_eighth_db.to_le_bytes());
            }

            notes_payload.push(note.variants.len() as u8);
            for var in &note.variants {
                notes_payload.extend_from_slice(&var.signature.to_le_bytes());
                notes_payload.extend_from_slice(&var.instrument.to_le_bytes());
                notes_payload.push(var.pitch);
                notes_payload.push(var.match_rule as u8);
            }
        }
        append_block(
            &mut blocks,
            BLOCK_NOTES,
            BLOCK_FLAG_REQUIRED,
            &notes_payload,
        );

        // 2. Segments block.
        let mut segs_payload = Vec::new();
        segs_payload.extend_from_slice(&(score.segments.len() as u16).to_le_bytes());
        for seg in &score.segments {
            segs_payload.extend_from_slice(&seg.id.to_le_bytes());
            append_string(&mut segs_payload, &seg.name)?;
            segs_payload.extend_from_slice(&seg.start_tick.to_le_bytes());
            segs_payload.extend_from_slice(&seg.end_tick.to_le_bytes());
        }
        append_block(
            &mut blocks,
            BLOCK_SEGMENTS,
            BLOCK_FLAG_REQUIRED,
            &segs_payload,
        );

        // 3. Traversals block.
        let mut trav_payload = Vec::new();
        trav_payload.extend_from_slice(&(score.traversals.len() as u16).to_le_bytes());
        for trav in &score.traversals {
            trav_payload.extend_from_slice(&trav.id.to_le_bytes());
            let seg_count = u16::try_from(trav.segment_ids.len()).map_err(|_| {
                AudioPackError::new(
                    "SCORES_LIMIT_EXCEEDED",
                    "traversal segment count overflows u16",
                )
            })?;
            trav_payload.extend_from_slice(&seg_count.to_le_bytes());
            for &seg_id in &trav.segment_ids {
                trav_payload.extend_from_slice(&seg_id.to_le_bytes());
            }
        }
        append_block(
            &mut blocks,
            BLOCK_TRAVERSALS,
            BLOCK_FLAG_REQUIRED,
            &trav_payload,
        );

        // 4. Loop block.
        let mut loop_payload = Vec::new();
        if let Some(lp) = score.loop_region {
            loop_payload.push(1);
            loop_payload.extend_from_slice(&lp.entry_segment_id.to_le_bytes());
            loop_payload.extend_from_slice(&lp.loop_start_segment_id.to_le_bytes());
            loop_payload.extend_from_slice(&lp.loop_end_segment_id.to_le_bytes());
        } else {
            loop_payload.push(0);
        }
        append_block(&mut blocks, BLOCK_LOOP, BLOCK_FLAG_REQUIRED, &loop_payload);

        score_payloads.push((blocks, 4));
    }

    // Compute directory table size first so payload offsets are exact.
    let mut dir_size = 0usize;
    for score in scores {
        let id_len = u16::try_from(score.id.len())
            .map_err(|_| AudioPackError::new("SCORES_LIMIT_EXCEEDED", "score id overflows u16"))?;
        dir_size += 2 + (id_len as usize) + 4 + 4 + 2 + 8 + 4;
    }

    let payload_base = (HEADER_TOTAL_LEN + dir_size + BLOCK_CRC_LEN) as u64;
    let mut running_offset = payload_base;

    let mut dir_bytes = Vec::with_capacity(dir_size + BLOCK_CRC_LEN);
    for (i, score) in scores.iter().enumerate() {
        append_string(&mut dir_bytes, &score.id)?;
        dir_bytes.extend_from_slice(&score.capture_fps_num.to_le_bytes());
        dir_bytes.extend_from_slice(&score.capture_fps_den.to_le_bytes());
        dir_bytes.extend_from_slice(&score_payloads[i].1.to_le_bytes());
        dir_bytes.extend_from_slice(&running_offset.to_le_bytes());
        let len_u32 = u32::try_from(score_payloads[i].0.len()).map_err(|_| {
            AudioPackError::new("SCORES_LIMIT_EXCEEDED", "score payload overflows u32")
        })?;
        dir_bytes.extend_from_slice(&len_u32.to_le_bytes());
        running_offset += score_payloads[i].0.len() as u64;
    }
    let dir_crc = crc32c(&dir_bytes);
    dir_bytes.extend_from_slice(&dir_crc.to_le_bytes());

    let mut out = Vec::with_capacity(running_offset as usize);
    out.extend_from_slice(&MAGIC);
    out.extend_from_slice(&AUDIO_PACK_FORMAT_MAJOR.to_le_bytes());
    out.extend_from_slice(&AUDIO_PACK_FORMAT_MINOR.to_le_bytes());
    out.extend_from_slice(&(scores.len() as u32).to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes()); // flags
    let header_crc = crc32c(&out[..HEADER_BODY_LEN]);
    out.extend_from_slice(&header_crc.to_le_bytes());

    out.extend_from_slice(&dir_bytes);
    for (blocks, _) in score_payloads {
        out.extend_from_slice(&blocks);
    }

    Ok(out)
}

fn append_string(out: &mut Vec<u8>, s: &str) -> Result<(), AudioPackError> {
    let len = u16::try_from(s.len())
        .map_err(|_| AudioPackError::new("SCORES_LIMIT_EXCEEDED", "string length overflows u16"))?;
    out.extend_from_slice(&len.to_le_bytes());
    out.extend_from_slice(s.as_bytes());
    Ok(())
}

fn append_block(out: &mut Vec<u8>, block_type: u8, flags: u8, payload: &[u8]) {
    let start = out.len();
    out.push(block_type);
    out.push(flags);
    out.extend_from_slice(&(payload.len() as u32).to_le_bytes());
    out.extend_from_slice(payload);
    let crc = crc32c(&out[start..]);
    out.extend_from_slice(&crc.to_le_bytes());
}

struct DirEntry {
    id: String,
    capture_fps_num: u32,
    capture_fps_den: u32,
    block_count: u16,
    payload_offset: u64,
    payload_len: u32,
}

/// Parses and validates `audio/scores.bin`, checking CRCs and RNF-3 limits before allocating.
pub fn read_scores_bin(bytes: &[u8]) -> Result<Vec<Score>, AudioPackError> {
    if bytes.len() < HEADER_TOTAL_LEN {
        return Err(AudioPackError::new(
            "SCORES_TRUNCATED",
            "scores.bin is shorter than 20-byte header",
        ));
    }

    let mut cur = Cursor::new(bytes);
    let magic = cur.read_exact(4)?;
    if magic != MAGIC {
        return Err(AudioPackError::new(
            "SCORES_BAD_MAGIC",
            "scores.bin magic header mismatch",
        ));
    }
    let version_major = cur.read_u16()?;
    let _version_minor = cur.read_u16()?;
    if version_major != AUDIO_PACK_FORMAT_MAJOR {
        return Err(AudioPackError::new(
            "SCORES_UNSUPPORTED_VERSION",
            format!("unsupported scores.bin major version {version_major}"),
        ));
    }
    let score_count = cur.read_u32()? as usize;
    let _flags = cur.read_u32()?;
    let header_crc = cur.read_u32()?;
    if crc32c(&bytes[..HEADER_BODY_LEN]) != header_crc {
        return Err(AudioPackError::new(
            "SCORES_CRC_MISMATCH",
            "scores.bin header CRC32C mismatch",
        ));
    }

    // Validate score_count before allocating directory vector (RNF-9).
    check_reserve(
        score_count,
        MAX_ENTRIES_PER_PACK,
        MIN_DIR_ENTRY_LEN,
        cur.remaining().saturating_sub(BLOCK_CRC_LEN),
        "score_count",
    )?;

    let dir_start = cur.pos;
    let mut entries = Vec::with_capacity(score_count);
    for _ in 0..score_count {
        let id = cur.read_string()?;
        let capture_fps_num = cur.read_u32()?;
        let capture_fps_den = cur.read_u32()?;
        let block_count = cur.read_u16()?;
        let payload_offset = cur.read_u64()?;
        let payload_len = cur.read_u32()?;
        entries.push(DirEntry {
            id,
            capture_fps_num,
            capture_fps_den,
            block_count,
            payload_offset,
            payload_len,
        });
    }
    let dir_end = cur.pos;
    let dir_crc = cur.read_u32()?;
    if crc32c(&bytes[dir_start..dir_end]) != dir_crc {
        return Err(AudioPackError::new(
            "SCORES_CRC_MISMATCH",
            "scores.bin directory CRC32C mismatch",
        ));
    }

    let mut total_notes: usize = 0;
    let mut scores = Vec::with_capacity(score_count);

    for entry in entries {
        let start = usize::try_from(entry.payload_offset).map_err(|_| {
            AudioPackError::new("SCORES_TRUNCATED", "score payload offset overflows usize")
        })?;
        let len = entry.payload_len as usize;
        let end = start.checked_add(len).ok_or_else(|| {
            AudioPackError::new("SCORES_TRUNCATED", "score payload range overflows usize")
        })?;
        if end > bytes.len() {
            return Err(AudioPackError::new(
                "SCORES_TRUNCATED",
                format!("score '{}' payload extends past end of file", entry.id),
            ));
        }

        let mut bcur = Cursor::new(&bytes[start..end]);
        let mut notes = Vec::new();
        let mut segments = Vec::new();
        let mut traversals = Vec::new();
        let mut loop_region = None;

        for _ in 0..entry.block_count {
            let block_start = bcur.pos;
            if bcur.remaining() < BLOCK_HEADER_LEN + BLOCK_CRC_LEN {
                return Err(AudioPackError::new(
                    "SCORES_TRUNCATED",
                    format!("truncated block header in score '{}'", entry.id),
                ));
            }
            let block_type = bcur.read_u8()?;
            let block_flags = bcur.read_u8()?;
            let payload_len = bcur.read_u32()? as usize;
            if bcur.remaining() < payload_len + BLOCK_CRC_LEN {
                return Err(AudioPackError::new(
                    "SCORES_TRUNCATED",
                    format!("truncated block payload in score '{}'", entry.id),
                ));
            }
            let payload = bcur.read_exact(payload_len)?;
            let block_body_end = bcur.pos;
            let expected_crc = bcur.read_u32()?;
            let actual_crc = crc32c(&bytes[start + block_start..start + block_body_end]);
            if actual_crc != expected_crc {
                return Err(AudioPackError::new(
                    "SCORES_CRC_MISMATCH",
                    format!(
                        "CRC32C mismatch on block type {} in score '{}'",
                        block_type, entry.id
                    ),
                ));
            }

            let mut pcur = Cursor::new(payload);
            match block_type {
                BLOCK_NOTES => {
                    notes = parse_notes_block(&mut pcur, &entry.id, &mut total_notes)?;
                }
                BLOCK_SEGMENTS => {
                    segments = parse_segments_block(&mut pcur, &entry.id)?;
                }
                BLOCK_TRAVERSALS => {
                    traversals = parse_traversals_block(&mut pcur, &entry.id)?;
                }
                BLOCK_LOOP => {
                    loop_region = parse_loop_block(&mut pcur)?;
                }
                _ => {
                    if (block_flags & BLOCK_FLAG_REQUIRED) != 0 {
                        return Err(AudioPackError::new(
                            "SCORES_UNKNOWN_REQUIRED_BLOCK",
                            format!(
                                "unknown required block type {} in score '{}'",
                                block_type, entry.id
                            ),
                        ));
                    }
                }
            }
        }

        scores.push(Score {
            id: entry.id,
            capture_fps_num: entry.capture_fps_num,
            capture_fps_den: entry.capture_fps_den,
            notes,
            segments,
            traversals,
            loop_region,
        });
    }

    Ok(scores)
}

fn parse_notes_block(
    cur: &mut Cursor<'_>,
    score_id: &str,
    total_notes: &mut usize,
) -> Result<Vec<ScoreNote>, AudioPackError> {
    let note_count = cur.read_u32()? as usize;
    check_reserve(
        note_count,
        MAX_NOTES_PER_SCORE,
        MIN_NOTE_LEN,
        cur.remaining(),
        "note_count",
    )?;
    let next_total = total_notes.saturating_add(note_count);
    if next_total > MAX_NOTES_PER_PACK {
        return Err(AudioPackError::new(
            "SCORES_LIMIT_EXCEEDED",
            format!(
                "pack total note count {next_total} exceeds maximum {MAX_NOTES_PER_PACK} in score '{score_id}'"
            ),
        ));
    }
    *total_notes = next_total;

    let mut notes = Vec::with_capacity(note_count);
    for _ in 0..note_count {
        let signature = cur.read_u64()?;
        let instrument = cur.read_u64()?;
        let chip = cur.read_u8()?;
        let channel = cur.read_u8()?;
        let channel_type_raw = cur.read_u8()?;
        let channel_type = ChannelType::from_u8(channel_type_raw).ok_or_else(|| {
            AudioPackError::new(
                "SCORES_INVALID_ENUM",
                format!("invalid channel_type {channel_type_raw}"),
            )
        })?;
        let match_rule_raw = cur.read_u8()?;
        let match_rule = MatchRule::from_u8(match_rule_raw).ok_or_else(|| {
            AudioPackError::new(
                "SCORES_INVALID_ENUM",
                format!("invalid match_rule {match_rule_raw}"),
            )
        })?;
        let pitch = cur.read_u8()?;
        let intensity_eighth_db = cur.read_i16()?;
        let start_tick = cur.read_u64()?;
        let end_tick = cur.read_u64()?;
        let part_id = cur.read_u32()?;

        let ic_count = cur.read_u16()? as usize;
        check_reserve(
            ic_count,
            usize::from(u16::MAX),
            MIN_INTENSITY_CHANGE_LEN,
            cur.remaining(),
            "intensity_change_count",
        )?;
        let mut intensity_changes = Vec::with_capacity(ic_count);
        for _ in 0..ic_count {
            let tick = cur.read_u64()?;
            let intensity = cur.read_i16()?;
            intensity_changes.push(IntensityChange {
                tick,
                intensity_eighth_db: intensity,
            });
        }

        let var_count = cur.read_u8()? as usize;
        check_reserve(
            var_count,
            MAX_NOTE_VARIANTS_PER_NOTE,
            MIN_VARIANT_LEN,
            cur.remaining(),
            "variant_count",
        )?;
        let mut variants = Vec::with_capacity(var_count);
        for _ in 0..var_count {
            let v_sig = cur.read_u64()?;
            let v_inst = cur.read_u64()?;
            let v_pitch = cur.read_u8()?;
            let v_rule_raw = cur.read_u8()?;
            let v_rule = MatchRule::from_u8(v_rule_raw).ok_or_else(|| {
                AudioPackError::new(
                    "SCORES_INVALID_ENUM",
                    format!("invalid variant match_rule {v_rule_raw}"),
                )
            })?;
            variants.push(NoteVariant {
                signature: v_sig,
                instrument: v_inst,
                pitch: v_pitch,
                match_rule: v_rule,
            });
        }

        notes.push(ScoreNote {
            signature,
            instrument,
            chip,
            channel,
            channel_type,
            match_rule,
            pitch,
            intensity_eighth_db,
            start_tick,
            end_tick,
            part_id,
            intensity_changes,
            variants,
        });
    }
    Ok(notes)
}

fn parse_segments_block(
    cur: &mut Cursor<'_>,
    _score_id: &str,
) -> Result<Vec<ScoreSegment>, AudioPackError> {
    let seg_count = cur.read_u16()? as usize;
    check_reserve(
        seg_count,
        MAX_SEGMENTS_PER_SCORE,
        MIN_SEGMENT_LEN,
        cur.remaining(),
        "segment_count",
    )?;
    let mut segments = Vec::with_capacity(seg_count);
    for _ in 0..seg_count {
        let id = cur.read_u32()?;
        let name = cur.read_string()?;
        let start_tick = cur.read_u64()?;
        let end_tick = cur.read_u64()?;
        segments.push(ScoreSegment {
            id,
            name,
            start_tick,
            end_tick,
        });
    }
    Ok(segments)
}

fn parse_traversals_block(
    cur: &mut Cursor<'_>,
    _score_id: &str,
) -> Result<Vec<ScoreTraversal>, AudioPackError> {
    let trav_count = cur.read_u16()? as usize;
    check_reserve(
        trav_count,
        MAX_TRAVERSALS_PER_SCORE,
        MIN_TRAVERSAL_LEN,
        cur.remaining(),
        "traversal_count",
    )?;
    let mut traversals = Vec::with_capacity(trav_count);
    for _ in 0..trav_count {
        let id = cur.read_u32()?;
        let seg_count = cur.read_u16()? as usize;
        check_reserve(
            seg_count,
            MAX_SEGMENTS_PER_SCORE,
            4,
            cur.remaining(),
            "traversal_segment_count",
        )?;
        let mut segment_ids = Vec::with_capacity(seg_count);
        for _ in 0..seg_count {
            segment_ids.push(cur.read_u32()?);
        }
        traversals.push(ScoreTraversal { id, segment_ids });
    }
    Ok(traversals)
}

fn parse_loop_block(cur: &mut Cursor<'_>) -> Result<Option<ScoreLoop>, AudioPackError> {
    let has_loop = cur.read_u8()?;
    if has_loop == 0 {
        return Ok(None);
    }
    let entry_segment_id = cur.read_u32()?;
    let loop_start_segment_id = cur.read_u32()?;
    let loop_end_segment_id = cur.read_u32()?;
    Ok(Some(ScoreLoop {
        entry_segment_id,
        loop_start_segment_id,
        loop_end_segment_id,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample_score() -> Score {
        Score {
            id: "boss_theme".to_owned(),
            capture_fps_num: 60,
            capture_fps_den: 1,
            notes: vec![ScoreNote {
                signature: 0x1122_3344_5566_7788,
                instrument: 0xAABB_CCDD_EEFF_0011,
                chip: 0,
                channel: 2,
                channel_type: ChannelType::Fm,
                match_rule: MatchRule::Exact,
                pitch: 60,
                intensity_eighth_db: -16,
                start_tick: 0,
                end_tick: 120,
                part_id: 1,
                intensity_changes: vec![IntensityChange {
                    tick: 60,
                    intensity_eighth_db: -24,
                }],
                variants: vec![NoteVariant {
                    signature: 0x9988_7766_5544_3322,
                    instrument: 0xAABB_CCDD_EEFF_0011,
                    pitch: 62,
                    match_rule: MatchRule::InstrumentAndPitch,
                }],
            }],
            segments: vec![
                ScoreSegment {
                    id: 1,
                    name: "Intro".to_owned(),
                    start_tick: 0,
                    end_tick: 60,
                },
                ScoreSegment {
                    id: 2,
                    name: "Loop".to_owned(),
                    start_tick: 60,
                    end_tick: 120,
                },
            ],
            traversals: vec![ScoreTraversal {
                id: 1,
                segment_ids: vec![1, 2],
            }],
            loop_region: Some(ScoreLoop {
                entry_segment_id: 1,
                loop_start_segment_id: 2,
                loop_end_segment_id: 2,
            }),
        }
    }

    #[test]
    fn roundtrip_scores_bin_matches_field_by_field() {
        let scores = vec![sample_score()];
        let bytes = write_scores_bin(&scores).expect("write_scores_bin should succeed");
        let parsed = read_scores_bin(&bytes).expect("read_scores_bin should succeed");
        assert_eq!(parsed, scores);
    }

    /// T-FMT-5: rejects truncated block, altered CRC, and out-of-bounds count without allocating.
    #[test]
    fn t_fmt_5_rejects_truncated_corrupt_crc_and_limit_exceeded() {
        let scores = vec![sample_score()];
        let valid = write_scores_bin(&scores).expect("valid scores.bin");

        // 1. Truncated block.
        let truncated = &valid[..valid.len() - 5];
        let err = read_scores_bin(truncated).expect_err("truncated payload must fail");
        assert_eq!(err.code, "SCORES_TRUNCATED");

        // 2. Altered CRC (flip last byte of the binary, which is inside the last block's CRC).
        let mut corrupt_crc = valid.clone();
        let last = corrupt_crc.len() - 1;
        corrupt_crc[last] ^= 0xFF;
        let err = read_scores_bin(&corrupt_crc).expect_err("corrupt CRC must fail");
        assert_eq!(err.code, "SCORES_CRC_MISMATCH");

        // 3. Declared count exceeding RNF-3 limit in header (without allocating 100M entries).
        let mut huge_count = valid.clone();
        let bad_score_count: u32 = 100_000_000;
        huge_count[8..12].copy_from_slice(&bad_score_count.to_le_bytes());
        let new_header_crc = crc32c(&huge_count[..HEADER_BODY_LEN]);
        huge_count[16..20].copy_from_slice(&new_header_crc.to_le_bytes());
        let err = read_scores_bin(&huge_count).expect_err("exceeding limit must fail");
        assert_eq!(err.code, "SCORES_LIMIT_EXCEEDED");

        // 4. Declared note_count exceeding MAX_NOTES_PER_SCORE inside a notes block.
        let mut fake_notes_block = Vec::new();
        fake_notes_block.extend_from_slice(&((MAX_NOTES_PER_SCORE as u32) + 1).to_le_bytes());
        let mut block_buf = Vec::new();
        append_block(
            &mut block_buf,
            BLOCK_NOTES,
            BLOCK_FLAG_REQUIRED,
            &fake_notes_block,
        );
        // Strip header+crc from block_buf to pass payload to parse_notes_block via Cursor.
        let mut cur = Cursor::new(&fake_notes_block);
        let mut total_notes = 0usize;
        let err = parse_notes_block(&mut cur, "test", &mut total_notes)
            .expect_err("note_count > MAX_NOTES_PER_SCORE must fail");
        assert_eq!(err.code, "SCORES_LIMIT_EXCEEDED");
        assert_eq!(total_notes, 0);
    }

    #[test]
    fn write_scores_bin_rejects_limit_exceeded_and_bad_headers() {
        // 1. Truncated / bad magic header
        assert_eq!(
            read_scores_bin(&[0u8; 4]).unwrap_err().code,
            "SCORES_TRUNCATED"
        );
        let mut bad_magic = vec![0u8; 20];
        bad_magic[0..4].copy_from_slice(b"NOPE");
        assert_eq!(
            read_scores_bin(&bad_magic).unwrap_err().code,
            "SCORES_BAD_MAGIC"
        );

        // 2. Too many scores (> MAX_ENTRIES_PER_PACK)
        let base_score = Score {
            id: "s".to_owned(),
            capture_fps_num: 60,
            capture_fps_den: 1,
            notes: vec![],
            segments: vec![],
            traversals: vec![],
            loop_region: None,
        };
        let many_scores = vec![base_score.clone(); MAX_ENTRIES_PER_PACK + 1];
        assert_eq!(
            write_scores_bin(&many_scores).unwrap_err().code,
            "SCORES_LIMIT_EXCEEDED"
        );

        // 3. Too many notes in one score
        let note = ScoreNote {
            signature: 1,
            instrument: 1,
            chip: 0,
            channel: 0,
            channel_type: ChannelType::Fm,
            match_rule: MatchRule::Exact,
            pitch: 60,
            intensity_eighth_db: 0,
            start_tick: 0,
            end_tick: 10,
            part_id: 1,
            intensity_changes: vec![],
            variants: vec![],
        };
        let mut s_notes = base_score.clone();
        s_notes.notes = vec![note.clone(); MAX_NOTES_PER_SCORE + 1];
        assert_eq!(
            write_scores_bin(&[s_notes]).unwrap_err().code,
            "SCORES_LIMIT_EXCEEDED"
        );

        // 4. Too many segments in one score
        let mut s_segs = base_score.clone();
        s_segs.segments = vec![
            ScoreSegment {
                id: 1,
                name: "a".to_owned(),
                start_tick: 0,
                end_tick: 10,
            };
            MAX_SEGMENTS_PER_SCORE + 1
        ];
        assert_eq!(
            write_scores_bin(&[s_segs]).unwrap_err().code,
            "SCORES_LIMIT_EXCEEDED"
        );

        // 5. Too many traversals in one score
        let mut s_trav = base_score.clone();
        s_trav.traversals = vec![
            ScoreTraversal {
                id: 1,
                segment_ids: vec![1],
            };
            MAX_TRAVERSALS_PER_SCORE + 1
        ];
        assert_eq!(
            write_scores_bin(&[s_trav]).unwrap_err().code,
            "SCORES_LIMIT_EXCEEDED"
        );

        // 6. Too many variants on one note
        let mut s_vars = base_score;
        let mut n_vars = note;
        n_vars.variants = vec![
            NoteVariant {
                signature: 2,
                instrument: 2,
                pitch: 60,
                match_rule: MatchRule::Exact,
            };
            MAX_NOTE_VARIANTS_PER_NOTE + 1
        ];
        s_vars.notes = vec![n_vars];
        assert_eq!(
            write_scores_bin(&[s_vars]).unwrap_err().code,
            "SCORES_LIMIT_EXCEEDED"
        );
    }
}
