# Audio Pack v2 Format (`audio/catalog.toml` & `audio/scores.bin`)

**Status:** specification for format v2 (`major = 2`, `minor = 0`).
**Last verified:** 2026-12-13

This document defines the v2 audio pack format inside an `.ay` archive. Every
legacy pack using `audio_events.toml`, missing `audio/catalog.toml`, or
declaring another major version is rejected in full with code
`PACK_LEGACY_FORMAT_UNSUPPORTED` (RF-14.2, D-6).

---

## 1. Archive Layout

An `.ay` pack with audio replacement contains two entries:

- `audio/catalog.toml`: human- and tool-readable catalog declaring format
  metadata, lanes, pieces, sequences, unreplaced scores, and SoundFont
  assignments.
- `audio/scores.bin`: little-endian binary score database with per-block
  CRC32C checksums and pre-allocation limit checks (RNF-3, RNF-9).

---

## 2. `audio/catalog.toml`

### 2.1 `[format]` (required)

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `version_major` | `u16` | *required* | Must be `2`. Any other value is rejected. |
| `version_minor` | `u16` | *required* | Minor format version (current: `0`). |
| `fingerprint_contract` | `string` | *required* | Fingerprint contract id (must match Engine contract `ayther-fp-v1`, RF-14.3). |
| `content_identity` | `string` | *required* | Non-empty content identity hash changing on every bake (RF-14.1). |

### 2.2 `[lanes.effects]` (optional)

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `max_simultaneous` | `u8` | `8` | Maximum simultaneous voices on the effects lane (`1..=32`, D-13). |

### 2.3 `[[piece]]` (optional, repeated)

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `id` | `string` | *required* | Unique non-empty piece identifier. |
| `lane` | `string` | *required* | `"main_music"`, `"secondary_music"`, `"effects"`, or `"voices"`. |
| `score_id` | `string` | *required* | Score identifier in `audio/scores.bin`. |
| `parts` | `array<table>` | `[]` | Parts (`id: u32`, `name: string`, `fixed: bool = true`, `independent: bool = false`). Max `32` parts. |
| `priority` | `u8` | `0` | Tie-break priority (`0..=255`, D-19). |
| `crossfade_ms` | `u32` | `50` | Crossfade duration in milliseconds for alternative/condition switches. |
| `no_variant` | `string` | `"hd_unsynced"` | `"hd_unsynced"` or `"original"` (RF-2.4). |
| `alternatives` | `array<table>` | `[]` | Alternatives (`id: string`, `sequence_id: string`, `conditions: array<table>`). Max `8`. |

### 2.4 `[[sequence]]` (optional, repeated)

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `id` | `string` | *required* | Unique non-empty sequence identifier. |
| `piece_id` | `string` | *none* | Owning piece identifier, if part of a piece. |
| `part_id` | `u32` | *none* | Part of the owning piece this sequence plays (`parts[].id`). Required when the piece declares more than one part; with a single part, a sequence without it plays that part. A part is played by at most one sequence; a sequence that a piece alternative targets may repeat its part or omit it. |
| `score_id` | `string` | *required* | Score identifier in `audio/scores.bin`. |
| `hd_asset_path` | `string` | *required* | Logical path of the HD audio asset inside the `.ay` archive. |
| `fixed` | `bool` | `true` | `true` for fixed parts, `false` for dynamic parts (RF-5.5). |
| `independent` | `bool` | `false` | `true` if the sequence coexists independently (RF-1.8). |
| `entry_point_samples` | `u64` | `0` | Entry point in native HD asset samples (RF-14.4). |
| `fade_in_ms` | `u16` | `0` | Fade-in duration in milliseconds. |
| `fade_out_ms` | `u16` | `100` | Fade-out duration in milliseconds. |
| `volume_eighth_db` | `i16` | `0` | Authored gain offset in 0.125 dB steps (`0` = 0 dB). |
| `no_variant` | `string` | `"hd_unsynced"` | `"hd_unsynced"` or `"original"` (RF-2.4). |
| `conditions` | `array<table>` | `[]` | `{ expression: string, weight: u8 }` (`weight` in `1..=8`, max `16`, D-30). |
| `correspondence_points` | `array<table>` | `[]` | `{ score_tick: u64, hd_sample_pos: u64 }`, strictly increasing (max `1024`, RF-2.3). |
| `tempo_variants` | `array<table>` | `[]` | `{ id, hd_asset_path, ratio_num, ratio_den, correspondence_points }` (max `8`, RF-2.5). The ratio is game ticks per score tick: `5/6` is a game playing 20 % faster than the score. A variant's correspondence points are in its own recording's native samples; without them, score tick 0 is its first sample. |

### 2.5 `[[unreplaced_score]]` (optional, repeated)

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `id` | `string` | *required* | Unique non-empty identifier. |
| `score_id` | `string` | *required* | Score identifier in `audio/scores.bin`. |
| `lane` | `string` | *required* | Lane whose volume control applies to this score's notes (RF-9.5). |

### 2.6 `[[soundfont]]` (optional, repeated)

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `id` | `string` | *required* | Unique non-empty assignment identifier. |
| `instrument_hash` | `string` | *required* | Hex-encoded 64-bit instrument identity (`"0x..."`). |
| `bank` | `u16` | *required* | SoundFont bank number. |
| `preset` | `u16` | *required* | SoundFont preset number. |
| `gain_eighth_db` | `i16` | `0` | Gain offset in 0.125 dB steps. |
| `lane` | `string` | `"main_music"` | Fallback lane when notes are not claimed by a tracked piece. |

---

## 3. Extension & Unknown-Field Rules (RF-11.5, Rule 14)

- Unknown keys inside any standard table (`[format]`, `[lanes]`, `[[piece]]`,
  `[[sequence]]`, `[[unreplaced_score]]`, `[[soundfont]]`, or top-level) are
  **rejected** with `CATALOG_UNKNOWN_KEY`.
- Forward-compatible minor-version fields live under `[ext.<name>]`:
  - Must declare `required = true | false` (boolean).
  - If `required = false`: unknown `[ext.<name>]` is **ignored with a warning**.
  - If `required = true` or `required` is missing/non-boolean: **rejected** with
    `CATALOG_UNSUPPORTED_EXTENSION`.

### `[ext.order]`: lanes and order of a piece (D-33)

```toml
[ext.order]
required = false

[[ext.order.piece]]
id = "0x0000000000000001"
lanes = [
  { sequences = ["intro", "loop_a", "loop_a", "loop_b"], repeat = [2, 3] },
  { sequences = ["part_1", "part_2", "part_3"], repeat = [1, 2] }
]
```

- `id` is the piece the author sees. It names no `[[piece]]`: the bake may turn
  each of its sections into one.
- `lanes`: up to 32. The Sequences of a lane take turns; those of different
  lanes sound together. The first lane holds the sections.
- `sequences`: ids of `[[sequence]]`, in the order they play. The same one may
  appear several times, always in one lane. Up to 4096 in the whole pack.
- `repeat`: first and last index, both included, of what comes back.
- It is a hint for ties, so with `required = false` an invalid one is ignored
  with a warning and the pack opens. With `required = true` it is rejected with
  `CATALOG_INVALID_FIELD`. Readers without this table ignore it.

---

## 4. `audio/scores.bin`

All integers are little-endian. All CRC32C checksums use Castagnoli (`0x82F63B78`).
All counts are validated against RNF-3 limits and remaining input length
**before** allocating memory (RNF-9).

1. **Header (20 bytes):**
   - `magic: [u8; 4]` = `b"AYSC"`
   - `version_major: u16` = `2`
   - `version_minor: u16` = `0`
   - `score_count: u32` (`<= 4096`)
   - `flags: u32` = `0`
   - `header_crc32c: u32` (over bytes `0..16`)
2. **Score Directory Table + `dir_crc32c: u32`:**
   - Repeated `score_count` times: `id` (`u16` len + UTF-8), `capture_fps_num: u32`,
     `capture_fps_den: u32`, `block_count: u16`, `payload_offset: u64`,
     `payload_len: u32`.
3. **Score Blocks (each block):**
   - `block_type: u8` (`0x01` notes, `0x02` segments, `0x03` traversals, `0x04` loop)
   - `flags: u8` (`bit 0 = required`; unknown blocks with `required = 1` are
     rejected with `SCORES_UNKNOWN_REQUIRED_BLOCK`, with `required = 0` are
     ignored with a warning)
   - `payload_len: u32`
   - `payload: [u8; payload_len]`
   - `block_crc32c: u32` (over `block_type`, `flags`, `payload_len`, `payload`)

---

## 5. RNF-3 Pack Limits

| Limit | Maximum |
| --- | ---: |
| Combined pieces, sequences, and unreplaced scores | 4,096 |
| Notes per score | 65,536 |
| Total notes per pack | 1,000,000 |
| Parts per piece | 32 |
| Tempo variants per sequence | 8 |
| Correspondence points per sequence or tempo variant | 1,024 |
| Effects lane `max_simultaneous` | 1..=32 (default 8) |
| Note variants per score position | 8 |
| Segments per score | 256 |
| Traversals per score | 256 |
| Conditions per sequence | 16 |
| Condition weight | 1..=8 |
| Alternatives per piece or independent sequence | 8 |
| Priority | 0..=255 |

---

## 6. Rejection Codes

| Code | Meaning |
| --- | --- |
| `PACK_LEGACY_FORMAT_UNSUPPORTED` | Legacy `audio_events.toml`, missing `audio/catalog.toml`, or unsupported major version (RF-14.2). |
| `FORMAT_MISSING_VERSION` | `[format]` is missing `version_major` or `version_minor`. |
| `FORMAT_UNSUPPORTED_VERSION` | Unknown major or unsupported minor version (RNF-4). |
| `FORMAT_FINGERPRINT_MISMATCH` | `fingerprint_contract` does not match the Engine contract (RF-14.3). |
| `FORMAT_INVALID_IDENTITY` | `content_identity` is empty or invalid (RF-14.1). |
| `CATALOG_PARSE_ERROR` | Malformed TOML syntax or type mismatch. |
| `CATALOG_UNKNOWN_KEY` | Unknown key in a standard catalog table (RF-11.5). |
| `CATALOG_UNSUPPORTED_EXTENSION` | Unknown `[ext.*]` with `required = true` or missing `required` (RF-11.5). |
| `CATALOG_INVALID_FIELD` | Invalid field value (e.g. out-of-range weight, priority, or effects limit). |
| `CATALOG_DUPLICATE_ID` | Duplicate piece, sequence, unreplaced score, or SoundFont identifier. |
| `CROSS_MISSING_SCORE` | Piece, sequence, or unreplaced score references a missing or empty score (RF-2.1). |
| `CROSS_UNORDERED_NOTES` | Score notes are not ordered by ascending `start_tick` (RF-2.1). |
| `CROSS_INVALID_CORRESPONDENCE` | Correspondence points are not strictly increasing or fall outside score/asset bounds (RF-2.3). |
| `CROSS_TEMPO_VARIANT_INVALID` | Tempo variant ratio invalid or too close to 1.0 / another variant (RF-2.5, D-18). |
| `CROSS_PART_POLICY_MISMATCH` | Parts of a multi-part piece disagree on `no_variant` or tempo variants (RF-2.4, RF-2.5). |
| `CROSS_PART_LINK_INVALID` | A sequence's `part_id` is missing where the piece has more than one part, names a part the piece does not declare, is set without `piece_id`, or repeats a part another sequence plays; or its `piece_id` names no piece. |
| `CROSS_HD_POS_OUT_OF_RANGE` | HD sample position falls outside the declared HD asset length (RF-14.4). |
| `LIMIT_EXCEEDED` | Pack exceeds an RNF-3 limit (message names the limit). |
| `SCORES_TRUNCATED` | `audio/scores.bin` ended unexpectedly. |
| `SCORES_BAD_MAGIC` | `audio/scores.bin` missing `AYSC` magic. |
| `SCORES_UNSUPPORTED_VERSION` | Unsupported `audio/scores.bin` version. |
| `SCORES_CRC_MISMATCH` | CRC32C mismatch in header, directory, or block. |
| `SCORES_LIMIT_EXCEEDED` | Binary count exceeds RNF-3 limit (rejected before allocation, RNF-9). |
| `SCORES_UNKNOWN_REQUIRED_BLOCK` | Unknown binary block marked `required = 1`. |
| `AUDIO_PACK_WRITE_FAILED` | Writing only: the builder could not write the files to disk (section 7). |

Every code has an English and a Spanish message (`locale_tag` `"en"` or
`"es"`).

---

## 7. Writing a Pack

Tools do not write these files themselves: they describe the audio to the
Engine's builder, which writes them (spec 015 RF-2, DT-2). The C ABI is the
`ayther_audio_pack_builder_*` family of `ayther_core_ffi.h`; the C++ wrapper is
`ayther::engine::AudioPackBuilder` (`include/ayther/engine/audio_pack_builder.hpp`).

- **Description.** The add functions take the same structs the reader returns
  (`AytherAudioPackPieceInfo`, `...SequenceInfo`, `...ScoreInfo`,
  `...NoteInfo`, ...), with their counts ignored; parts, alternatives,
  conditions, correspondence points, tempo variants, notes, intensity
  changes, variants, segments and traversals are added to their parent by id.
  A call with an unknown parent or an out-of-range enum value returns false
  and adds nothing.
- **Extensions.** `add_extension(name, required, body)` appends
  `[ext.<name>]` with `required` and the TOML lines of `body`; `name` is a
  bare TOML key.
- **Content identity.** Given, or derived from the content (SHA-256 of the
  catalog and the scores) when it is empty, so every bake that changes
  something changes it (RF-14.1).
- **Validation.** Every write reads its own result back with the reader
  (`ayther_audio_pack_open`) and runs the cross validation, with the asset
  lengths declared by `set_asset_length` (`CROSS_HD_POS_OUT_OF_RANGE`). A
  rejected pack writes nothing and fails with the reader's code, so a pack
  the builder writes is a pack the Engine opens.
- **Output.** `write(dir)` writes `<dir>/audio/catalog.toml` and
  `<dir>/audio/scores.bin`, each through a temporary file and a rename;
  `serialize()` returns both in memory (the Lab's preview, section 8).
- **Codes it cannot produce.** The builder writes the format header, only the
  standard keys and a well-formed binary, so `PACK_LEGACY_FORMAT_UNSUPPORTED`,
  `FORMAT_MISSING_VERSION`, `FORMAT_UNSUPPORTED_VERSION`,
  `FORMAT_FINGERPRINT_MISMATCH`, `CATALOG_UNKNOWN_KEY` and the `SCORES_*`
  codes other than `SCORES_LIMIT_EXCEEDED` only come from a pack written
  elsewhere.

### 7.1 A Score From Note Events (E-2)

`add_score_from_notes(score_id, fps_num, fps_den, first_frame, events, part_id)`
builds a score from the note events of a captured stretch: the events the
session publishes in `FrameView::audio_notes` (section 8), which are the ones
the recognition model consumes. The rule is the Engine's, so the Lab and the
game do not reimplement it (spec 015 RF-4.13):

- A note starts at its `note_on` and ends at the `note_off` of its channel (or
  at the next `note_on` of the channel). A note still sounding at the end of
  the stretch has an unknown end.
- Ticks are game frames counted from `first_frame`.
- `note_change` events add intensity changes; a pitch change does not change
  the note (its `pitch` is the initial pitch, RF-2.2).
- Notes of untrusted channels are left out: the model never matches them.
- The channel type comes from the chip and channel (FM channel 6 as DAC when
  the event has no pitch and its signature is its instrument; PSG channel 4
  as noise). The match rule follows the channel type: `exact` on channels
  with a pitch (FM, PSG tone, PCM), `instrument_only` on DAC and PSG noise,
  whose pitch says nothing. Relaxing a tonal note is the author's decision.
- Notes are ordered by start tick, then chip and channel. Every note belongs to
  `part_id`.
- The Engine does not determine segments yet: the score has one segment that
  covers it, traversed once, without a loop (spec 015 DT-5). The author
  divides it.

---

## 8. The Pack in the Session

- `AytherSession::set_pack` opens the pack's audio with the reader and runs the
  recognition model on every frame's chip writes; what it decides plays on the
  HD mixer (see [Audio recognition](AUDIO_RECOGNITION.md#5-in-the-session)).
  Besides each sequence's summary (`ayther_audio_pack_sequence_at`, with
  `part_id`), it reads the points that place the HD audio and the tempo
  variants: `ayther_audio_pack_sequence_correspondence_at`,
  `ayther_audio_pack_sequence_tempo_variant_at` and
  `ayther_audio_pack_sequence_tempo_variant_correspondence_at`.
- The reader gives back every entry the builder writes, so an authoring tool
  reads its project whole (spec 015 AL-3.03): besides the accessors above,
  `ayther_audio_pack_piece_alternative_at`,
  `ayther_audio_pack_piece_alternative_condition_at`,
  `ayther_audio_pack_sequence_condition_at`,
  `ayther_audio_pack_unreplaced_score_count` / `_at`,
  `ayther_audio_pack_soundfont_count` / `_at` and
  `ayther_audio_pack_score_note_intensity_change_count` / `_at`. A condition's
  expression comes back through a caller buffer, with its length to grow the
  buffer and retry. Of the `[ext.*]` tables only `[ext.order]` is read back:
  `ayther_audio_pack_order_lane_count` / `_at` and
  `ayther_audio_pack_order_block_at`.
- `set_audio_note_capture(true)` runs the note detector without an audio pack;
  `FrameView::audio_notes` then carries every frame's note events, also with
  HD audio off (spec 015 E-3, DT-3).
- `set_audio_pack_memory(catalog_toml, scores_bin, len, asset_root)` takes the
  two files of section 7 from memory and replaces the pack's audio until
  `clear_audio_pack_memory()`. It is validated as a pack's audio is (a
  rejected one changes nothing and fails with `"CODE: message"`), and its HD
  assets are read from disk under `asset_root`. The Lab's preview plays this
  way, by the game's path (spec 015 DT-4).
