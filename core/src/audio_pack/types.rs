//! Data model, RNF-3 limits, and error codes for the v2 audio pack format.

use serde::{Deserialize, Serialize};
use std::fmt;

/// Current major version of the v2 audio pack format.
pub const AUDIO_PACK_FORMAT_MAJOR: u16 = 2;
/// Current minor version of the v2 audio pack format.
pub const AUDIO_PACK_FORMAT_MINOR: u16 = 0;

/// Maximum combined pieces and sequences per pack (RNF-3).
pub const MAX_ENTRIES_PER_PACK: usize = 4_096;
/// Maximum notes per score (RNF-3).
pub const MAX_NOTES_PER_SCORE: usize = 65_536;
/// Maximum total notes across all scores in a pack (RNF-3).
pub const MAX_NOTES_PER_PACK: usize = 1_000_000;
/// Maximum parts per piece (RNF-3).
pub const MAX_PARTS_PER_PIECE: usize = 32;
/// Maximum tempo variants per sequence (RNF-3).
pub const MAX_TEMPO_VARIANTS_PER_SEQUENCE: usize = 8;
/// Maximum correspondence points per sequence or tempo variant (RNF-3).
pub const MAX_CORRESPONDENCE_POINTS: usize = 1_024;
/// Maximum simultaneous effects lane limit (RNF-3).
pub const MAX_EFFECTS_LANE_LIMIT: u8 = 32;
/// Default simultaneous effects lane limit (RNF-3).
pub const DEFAULT_EFFECTS_LANE_LIMIT: u8 = 8;
/// Maximum note variants per score note position (RNF-3).
pub const MAX_NOTE_VARIANTS_PER_NOTE: usize = 8;
/// Maximum segments per score (RNF-3).
pub const MAX_SEGMENTS_PER_SCORE: usize = 256;
/// Maximum traversals per score (RNF-3).
pub const MAX_TRAVERSALS_PER_SCORE: usize = 256;
/// Maximum conditions per sequence (RNF-3).
pub const MAX_CONDITIONS_PER_SEQUENCE: usize = 16;
/// Maximum alternatives per piece or independent sequence (RNF-3).
pub const MAX_ALTERNATIVES_PER_ENTRY: usize = 8;

/// Sentinel value indicating an unknown note end tick (RF-2.1).
pub const UNKNOWN_END_TICK: u64 = u64::MAX;

/// Stable error returned when reading, validating, or writing an audio pack.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AudioPackError {
    /// Stable machine-readable error code in English.
    pub code: &'static str,
    /// Diagnostic detail in English.
    pub message: String,
}

impl AudioPackError {
    /// Creates a new [`AudioPackError`] with a stable code and diagnostic message.
    pub fn new(code: &'static str, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
        }
    }
}

impl fmt::Display for AudioPackError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}: {}", self.code, self.message)
    }
}

impl std::error::Error for AudioPackError {}

/// Playback lane assigned to a piece.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum LaneKind {
    /// Primary music lane (1 active piece).
    MainMusic = 0,
    /// Secondary music / jingle lane.
    SecondaryMusic = 1,
    /// Sound effects lane (1..=32 simultaneous voices).
    Effects = 2,
    /// Voices lane (1 active voice with priority).
    Voices = 3,
}

/// Note matching rule declared on a score note or variant (RF-2.2).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum MatchRule {
    /// Exact match (signature + pitch).
    Exact = 0,
    /// Match by instrument identity and pitch.
    InstrumentAndPitch = 1,
    /// Match by instrument identity only.
    InstrumentOnly = 2,
}

impl MatchRule {
    /// Converts a wire byte into a [`MatchRule`].
    pub fn from_u8(v: u8) -> Option<Self> {
        match v {
            0 => Some(Self::Exact),
            1 => Some(Self::InstrumentAndPitch),
            2 => Some(Self::InstrumentOnly),
            _ => None,
        }
    }
}

/// Sound chip channel classification stored in `scores.bin`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ChannelType {
    /// YM2612 FM channel.
    Fm = 0,
    /// YM2612 channel 6 in DAC PCM mode.
    Dac = 1,
    /// SN76489 PSG tone channel.
    PsgTone = 2,
    /// SN76489 PSG noise channel.
    PsgNoise = 3,
    /// Sega CD RF5C164 PCM channel.
    Pcm = 4,
}

impl ChannelType {
    /// Converts a wire byte into a [`ChannelType`].
    pub fn from_u8(v: u8) -> Option<Self> {
        match v {
            0 => Some(Self::Fm),
            1 => Some(Self::Dac),
            2 => Some(Self::PsgTone),
            3 => Some(Self::PsgNoise),
            4 => Some(Self::Pcm),
            _ => None,
        }
    }
}

/// Fallback policy when no tempo variant matches a measured tempo (RF-2.4).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum NoVariantPolicy {
    /// Play HD audio unsynchronized at its own tempo (default).
    #[default]
    HdUnsynced,
    /// Leave original emulator audio playing.
    Original,
}

/// `[format]` header in `audio/catalog.toml`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct FormatHeader {
    /// Major format version (must be 2).
    pub version_major: u16,
    /// Minor format version.
    pub version_minor: u16,
    /// Fingerprint contract identifier (RF-14.3).
    pub fingerprint_contract: String,
    /// Content identity hash changing on every bake (RF-14.1).
    pub content_identity: String,
}

/// `[lanes.effects]` configuration in `audio/catalog.toml`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct EffectsLaneConfig {
    /// Maximum simultaneous effects in the effects lane (`1..=32`).
    pub max_simultaneous: u8,
}

impl Default for EffectsLaneConfig {
    fn default() -> Self {
        Self {
            max_simultaneous: DEFAULT_EFFECTS_LANE_LIMIT,
        }
    }
}

/// `[lanes]` configuration in `audio/catalog.toml`.
#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
pub struct LanesConfig {
    /// Effects lane settings.
    #[serde(default)]
    pub effects: EffectsLaneConfig,
}

/// A part belonging to a [`Piece`].
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Part {
    /// Numeric part identifier referenced by score notes.
    pub id: u32,
    /// Human-readable part name.
    pub name: String,
    /// Whether the part is fixed (`true`) or dynamic (`false`).
    pub fixed: bool,
    /// Whether the part behaves as an independent sequence.
    pub independent: bool,
}

/// Condition with weight evaluated against game memory (RF-10, D-30).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Condition {
    /// Condition expression string compiled by `conditions.rs`.
    pub expression: String,
    /// Weight in `1..=8`.
    pub weight: u8,
}

/// Alternative sequence bound to a piece or independent sequence.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Alternative {
    /// Alternative identifier.
    pub id: String,
    /// Target sequence identifier.
    pub sequence_id: String,
    /// Conditions required to select this alternative.
    #[serde(default)]
    pub conditions: Vec<Condition>,
}

/// Piece entry (`[[piece]]`) in `audio/catalog.toml`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Piece {
    /// Unique piece identifier.
    pub id: String,
    /// Target lane.
    pub lane: LaneKind,
    /// Score identifier in `audio/scores.bin`.
    pub score_id: String,
    /// Parts belonging to this piece.
    #[serde(default)]
    pub parts: Vec<Part>,
    /// Author priority (`0..=255`).
    pub priority: u8,
    /// Crossfade duration in milliseconds for alternative/condition switches.
    pub crossfade_ms: u32,
    /// Policy when no tempo variant matches from the start (RF-2.4).
    #[serde(default)]
    pub no_variant: NoVariantPolicy,
    /// Declared alternatives.
    #[serde(default)]
    pub alternatives: Vec<Alternative>,
}

/// Pair mapping a score tick to an HD recording sample position (RF-2.3, RF-14.4).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct CorrespondencePoint {
    /// Position in the score in game-time ticks.
    pub score_tick: u64,
    /// Position in the HD audio file at its native sample rate.
    pub hd_sample_pos: u64,
}

/// Tempo variant of a [`Sequence`] (RF-2.5).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct TempoVariant {
    /// Variant identifier.
    pub id: String,
    /// HD asset path for this tempo variant.
    pub hd_asset_path: String,
    /// Rational tempo ratio numerator relative to the score (`ratio_num / ratio_den`).
    pub ratio_num: u32,
    /// Rational tempo ratio denominator relative to the score.
    pub ratio_den: u32,
    /// Correspondence points within the variant recording.
    #[serde(default)]
    pub correspondence_points: Vec<CorrespondencePoint>,
}

/// Sequence entry (`[[sequence]]`) in `audio/catalog.toml`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Sequence {
    /// Unique sequence identifier.
    pub id: String,
    /// Owning piece identifier, if part of a piece.
    pub piece_id: Option<String>,
    /// Part of the owning piece this sequence plays. Required when the piece
    /// declares more than one part; optional with a single part.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub part_id: Option<u32>,
    /// Score identifier in `audio/scores.bin`.
    pub score_id: String,
    /// HD asset path inside the pack.
    pub hd_asset_path: String,
    /// Whether this sequence is fixed (`true`) or dynamic (`false`).
    pub fixed: bool,
    /// Whether this sequence is independent.
    pub independent: bool,
    /// Entry point in native HD samples.
    pub entry_point_samples: u64,
    /// Fade-in duration in milliseconds.
    pub fade_in_ms: u16,
    /// Fade-out duration in milliseconds.
    pub fade_out_ms: u16,
    /// Authored volume offset in 0.125 dB steps.
    pub volume_eighth_db: i16,
    /// Policy when no tempo variant matches from the start.
    #[serde(default)]
    pub no_variant: NoVariantPolicy,
    /// Conditions attached to this sequence.
    #[serde(default)]
    pub conditions: Vec<Condition>,
    /// Correspondence points between score ticks and native HD samples.
    #[serde(default)]
    pub correspondence_points: Vec<CorrespondencePoint>,
    /// Declared tempo variants.
    #[serde(default)]
    pub tempo_variants: Vec<TempoVariant>,
}

/// SoundFont assignment (`[[soundfont]]`) in `audio/catalog.toml`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SoundFontAssignment {
    /// Unique assignment identifier.
    pub id: String,
    /// Instrument identity hash (serialized as hex in TOML since TOML integers are signed i64).
    #[serde(with = "hex_u64")]
    pub instrument_hash: u64,
    /// SoundFont bank number.
    pub bank: u16,
    /// SoundFont preset number.
    pub preset: u16,
    /// Gain offset in 0.125 dB steps.
    pub gain_eighth_db: i16,
    /// Lane assigned when notes are not claimed by a tracked piece.
    pub lane: LaneKind,
}

mod hex_u64 {
    use serde::{Deserialize, Deserializer, Serializer};

    pub fn serialize<S: Serializer>(val: &u64, ser: S) -> Result<S::Ok, S::Error> {
        ser.serialize_str(&format!("0x{val:016x}"))
    }

    pub fn deserialize<'de, D: Deserializer<'de>>(de: D) -> Result<u64, D::Error> {
        let s = String::deserialize(de)?;
        let hex = s
            .strip_prefix("0x")
            .or_else(|| s.strip_prefix("0X"))
            .unwrap_or(&s);
        u64::from_str_radix(hex, 16).map_err(serde::de::Error::custom)
    }
}

/// Intensity change within a sustained note (RF-2.1).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct IntensityChange {
    /// Tick offset from score start.
    pub tick: u64,
    /// New intensity in 0.125 dB steps.
    pub intensity_eighth_db: i16,
}

/// Declared note variant at a score position (RF-2.2).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct NoteVariant {
    /// Variant event signature.
    pub signature: u64,
    /// Variant instrument identity.
    pub instrument: u64,
    /// Variant initial MIDI pitch (`255` for no pitch).
    pub pitch: u8,
    /// Matching rule for this variant.
    pub match_rule: MatchRule,
}

/// A single note in a [`Score`] (RF-2.1, RF-2.2).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ScoreNote {
    /// Event signature at key-on.
    pub signature: u64,
    /// Instrument identity hash.
    pub instrument: u64,
    /// Chip identifier (`0` = FM, `1` = PSG, `3` = PCM).
    pub chip: u8,
    /// Channel index within the chip.
    pub channel: u8,
    /// Channel type.
    pub channel_type: ChannelType,
    /// Matching rule for this note.
    pub match_rule: MatchRule,
    /// Initial MIDI pitch (`255` for no pitch).
    pub pitch: u8,
    /// Initial intensity in 0.125 dB steps.
    pub intensity_eighth_db: i16,
    /// Start tick in game time.
    pub start_tick: u64,
    /// End tick in game time, or [`UNKNOWN_END_TICK`].
    pub end_tick: u64,
    /// Owning part identifier (`0` if unassigned).
    pub part_id: u32,
    /// Intensity changes during the note.
    pub intensity_changes: Vec<IntensityChange>,
    /// Declared note variants at this position.
    pub variants: Vec<NoteVariant>,
}

/// Segment within a [`Score`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ScoreSegment {
    /// Segment identifier.
    pub id: u32,
    /// Segment name.
    pub name: String,
    /// Start tick in game time.
    pub start_tick: u64,
    /// End tick in game time.
    pub end_tick: u64,
}

/// Traversal path across segments of a [`Score`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ScoreTraversal {
    /// Traversal identifier.
    pub id: u32,
    /// Ordered segment identifiers.
    pub segment_ids: Vec<u32>,
}

/// Loop region of a [`Score`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ScoreLoop {
    /// Entry segment identifier.
    pub entry_segment_id: u32,
    /// First segment identifier of the loop.
    pub loop_start_segment_id: u32,
    /// Last segment identifier of the loop.
    pub loop_end_segment_id: u32,
}

/// Complete score stored in `audio/scores.bin`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Score {
    /// Unique score identifier referenced by the catalog.
    pub id: String,
    /// Capture frame rate numerator (e.g. `60` or `50`).
    pub capture_fps_num: u32,
    /// Capture frame rate denominator (e.g. `1`).
    pub capture_fps_den: u32,
    /// Ordered notes in the score.
    pub notes: Vec<ScoreNote>,
    /// Score segments.
    pub segments: Vec<ScoreSegment>,
    /// Score traversals.
    pub traversals: Vec<ScoreTraversal>,
    /// Optional loop specification.
    pub loop_region: Option<ScoreLoop>,
}

/// Lanes a piece may have in `[ext.order]`.
pub const MAX_ORDER_LANES_PER_PIECE: usize = 32;

/// One lane of a piece in `[ext.order]`: the Sequences that take turns, in
/// order. The same one may appear several times.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct OrderLane {
    /// Sequence ids, in the order they play.
    pub sequences: Vec<String>,
    /// First and last index of the run that repeats.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub repeat: Option<[u32; 2]>,
}

/// The order of an authored piece in `[ext.order]`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PieceOrder {
    /// The authored piece. It names no `[[piece]]`: its sections may each be one.
    pub id: String,
    /// The first lane holds the sections; the others sound over them.
    pub lanes: Vec<OrderLane>,
}

/// `[ext.order]`: a hint that breaks ties, never a rule.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct OrderExtension {
    /// Whether a reader that does not know it must reject the pack.
    pub required: bool,
    /// One entry per authored piece with an order.
    #[serde(default)]
    pub piece: Vec<PieceOrder>,
}

/// The `[ext.*]` tables this version reads.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct CatalogExtensions {
    /// `[ext.order]`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub order: Option<OrderExtension>,
}

impl CatalogExtensions {
    fn is_empty(&self) -> bool {
        self.order.is_none()
    }
}

/// Parsed `audio/catalog.toml` payload.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AudioCatalog {
    /// `[format]` header.
    pub format: FormatHeader,
    /// `[lanes]` configuration.
    #[serde(default)]
    pub lanes: LanesConfig,
    /// `[[piece]]` entries.
    #[serde(default)]
    pub piece: Vec<Piece>,
    /// `[[sequence]]` entries.
    #[serde(default)]
    pub sequence: Vec<Sequence>,
    /// `[[soundfont]]` entries.
    #[serde(default)]
    pub soundfont: Vec<SoundFontAssignment>,
    /// The known `[ext.*]` tables.
    #[serde(default, skip_serializing_if = "CatalogExtensions::is_empty")]
    pub ext: CatalogExtensions,
}

/// Complete v2 audio pack (catalog + binary scores).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AudioPack {
    /// Parsed `audio/catalog.toml`.
    pub catalog: AudioCatalog,
    /// Parsed `audio/scores.bin` scores.
    pub scores: Vec<Score>,
}
