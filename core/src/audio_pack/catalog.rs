//! Strict TOML catalog reader and validator (T-1.02..T-1.05, T-1.10).

use super::types::{
    AUDIO_PACK_FORMAT_MAJOR, AUDIO_PACK_FORMAT_MINOR, Alternative, AudioCatalog, AudioPackError,
    CatalogExtensions, Condition, CorrespondencePoint, DEFAULT_EFFECTS_LANE_LIMIT,
    EffectsLaneConfig, FormatHeader, LaneKind, LanesConfig, MAX_ALTERNATIVES_PER_ENTRY,
    MAX_CONDITIONS_PER_SEQUENCE, MAX_CORRESPONDENCE_POINTS, MAX_EFFECTS_LANE_LIMIT,
    MAX_ENTRIES_PER_PACK, MAX_ORDER_LANES_PER_PIECE, MAX_PARTS_PER_PIECE,
    MAX_TEMPO_VARIANTS_PER_SEQUENCE, NoVariantPolicy, OrderExtension, Part, Piece, Sequence,
    SoundFontAssignment, TempoVariant,
};
use std::collections::HashSet;
use toml::Value;

/// Fingerprint contract supported by this Engine version (RF-14.3).
pub const ENGINE_FINGERPRINT_CONTRACT: &str = "ayther-fp-v1";

/// Result of parsing `audio/catalog.toml`, including any non-fatal extension warnings.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CatalogParseOutcome {
    /// Parsed and validated catalog.
    pub catalog: AudioCatalog,
    /// Non-fatal warnings (e.g. ignored optional `[ext.*]` tables).
    pub warnings: Vec<String>,
}

fn check_allowed_keys(
    table: &toml::map::Map<String, Value>,
    allowed: &[&str],
    context: &str,
) -> Result<(), AudioPackError> {
    for key in table.keys() {
        if !allowed.contains(&key.as_str()) {
            return Err(AudioPackError::new(
                "CATALOG_UNKNOWN_KEY",
                format!("unknown key '{key}' in {context}"),
            ));
        }
    }
    Ok(())
}

fn req_str(
    table: &toml::map::Map<String, Value>,
    key: &str,
    ctx: &str,
) -> Result<String, AudioPackError> {
    match table.get(key) {
        Some(Value::String(s)) if !s.trim().is_empty() => Ok(s.clone()),
        Some(Value::String(_)) => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("'{key}' in {ctx} must not be empty"),
        )),
        Some(_) => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("'{key}' in {ctx} must be a string"),
        )),
        None => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("missing required key '{key}' in {ctx}"),
        )),
    }
}

fn opt_str(
    table: &toml::map::Map<String, Value>,
    key: &str,
    ctx: &str,
) -> Result<Option<String>, AudioPackError> {
    match table.get(key) {
        None => Ok(None),
        Some(Value::String(s)) if !s.trim().is_empty() => Ok(Some(s.clone())),
        Some(_) => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("'{key}' in {ctx} must be a non-empty string"),
        )),
    }
}

fn opt_bool(
    table: &toml::map::Map<String, Value>,
    key: &str,
    default: bool,
    ctx: &str,
) -> Result<bool, AudioPackError> {
    match table.get(key) {
        None => Ok(default),
        Some(Value::Boolean(b)) => Ok(*b),
        Some(_) => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("'{key}' in {ctx} must be a boolean"),
        )),
    }
}

fn req_i64(
    table: &toml::map::Map<String, Value>,
    key: &str,
    ctx: &str,
) -> Result<i64, AudioPackError> {
    match table.get(key) {
        Some(Value::Integer(v)) => Ok(*v),
        Some(_) => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("'{key}' in {ctx} must be an integer"),
        )),
        None => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("missing required key '{key}' in {ctx}"),
        )),
    }
}

fn opt_i64(
    table: &toml::map::Map<String, Value>,
    key: &str,
    default: i64,
    ctx: &str,
) -> Result<i64, AudioPackError> {
    match table.get(key) {
        None => Ok(default),
        Some(Value::Integer(v)) => Ok(*v),
        Some(_) => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("'{key}' in {ctx} must be an integer"),
        )),
    }
}

fn parse_lane(raw: &str, ctx: &str) -> Result<LaneKind, AudioPackError> {
    match raw {
        "main_music" => Ok(LaneKind::MainMusic),
        "secondary_music" => Ok(LaneKind::SecondaryMusic),
        "effects" => Ok(LaneKind::Effects),
        "voices" => Ok(LaneKind::Voices),
        _ => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("invalid lane '{raw}' in {ctx}"),
        )),
    }
}

fn parse_no_variant(raw: &str, ctx: &str) -> Result<NoVariantPolicy, AudioPackError> {
    match raw {
        "hd_unsynced" => Ok(NoVariantPolicy::HdUnsynced),
        "original" => Ok(NoVariantPolicy::Original),
        _ => Err(AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("invalid no_variant '{raw}' in {ctx}"),
        )),
    }
}

fn parse_hex_u64(raw: &str, ctx: &str) -> Result<u64, AudioPackError> {
    let hex = raw
        .strip_prefix("0x")
        .or_else(|| raw.strip_prefix("0X"))
        .unwrap_or(raw);
    u64::from_str_radix(hex, 16).map_err(|_| {
        AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("invalid hex u64 '{raw}' in {ctx}"),
        )
    })
}

fn parse_format_header(
    root: &toml::map::Map<String, Value>,
) -> Result<FormatHeader, AudioPackError> {
    let fmt_val = root
        .get("format")
        .ok_or_else(|| AudioPackError::new("FORMAT_MISSING_VERSION", "missing [format] table"))?;
    let fmt = fmt_val
        .as_table()
        .ok_or_else(|| AudioPackError::new("CATALOG_INVALID_FIELD", "[format] must be a table"))?;
    check_allowed_keys(
        fmt,
        &[
            "version_major",
            "version_minor",
            "fingerprint_contract",
            "content_identity",
        ],
        "[format]",
    )?;

    let major_i = match fmt.get("version_major") {
        Some(Value::Integer(v)) => *v,
        Some(_) => {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                "version_major must be an integer",
            ));
        }
        None => {
            return Err(AudioPackError::new(
                "FORMAT_MISSING_VERSION",
                "missing version_major in [format]",
            ));
        }
    };
    let minor_i = match fmt.get("version_minor") {
        Some(Value::Integer(v)) => *v,
        Some(_) => {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                "version_minor must be an integer",
            ));
        }
        None => {
            return Err(AudioPackError::new(
                "FORMAT_MISSING_VERSION",
                "missing version_minor in [format]",
            ));
        }
    };

    if major_i < i64::from(AUDIO_PACK_FORMAT_MAJOR) {
        return Err(AudioPackError::new(
            "PACK_LEGACY_FORMAT_UNSUPPORTED",
            format!("legacy pack major version {major_i} is unsupported; re-bake in AYTHER Lab"),
        ));
    }
    if major_i != i64::from(AUDIO_PACK_FORMAT_MAJOR)
        || minor_i < 0
        || minor_i > i64::from(AUDIO_PACK_FORMAT_MINOR)
    {
        return Err(AudioPackError::new(
            "FORMAT_UNSUPPORTED_VERSION",
            format!("unsupported audio pack version {major_i}.{minor_i}"),
        ));
    }

    let fp = req_str(fmt, "fingerprint_contract", "[format]")?;
    if fp != ENGINE_FINGERPRINT_CONTRACT {
        return Err(AudioPackError::new(
            "FORMAT_FINGERPRINT_MISMATCH",
            format!(
                "pack fingerprint contract '{fp}' does not match engine contract '{ENGINE_FINGERPRINT_CONTRACT}'"
            ),
        ));
    }

    let content_identity = match fmt.get("content_identity") {
        Some(Value::String(s)) if !s.trim().is_empty() => s.clone(),
        _ => {
            return Err(AudioPackError::new(
                "FORMAT_INVALID_IDENTITY",
                "content_identity must be a non-empty string",
            ));
        }
    };

    Ok(FormatHeader {
        version_major: major_i as u16,
        version_minor: minor_i as u16,
        fingerprint_contract: fp,
        content_identity,
    })
}

/// `[ext.order]`, or why it cannot be used.
fn parse_order(val: &Value, sequence: &[Sequence]) -> Result<OrderExtension, String> {
    let order: OrderExtension = val
        .clone()
        .try_into()
        .map_err(|e: toml::de::Error| e.message().to_owned())?;
    let known: HashSet<&str> = sequence.iter().map(|s| s.id.as_str()).collect();
    let mut pieces = HashSet::new();
    let mut placed = HashSet::new();
    let mut blocks = 0usize;
    for piece in &order.piece {
        if !pieces.insert(piece.id.as_str()) {
            return Err(format!("piece '{}' has two orders", piece.id));
        }
        if piece.lanes.len() > MAX_ORDER_LANES_PER_PIECE {
            return Err(format!("piece '{}' has too many lanes", piece.id));
        }
        for lane in &piece.lanes {
            blocks += lane.sequences.len();
            let own: HashSet<&str> = lane.sequences.iter().map(String::as_str).collect();
            for id in own {
                if !known.contains(id) {
                    return Err(format!("unknown sequence '{id}'"));
                }
                if !placed.insert(id) {
                    return Err(format!("sequence '{id}' is in two lanes"));
                }
            }
            if let Some([first, last]) = lane.repeat
                && (first > last || last as usize >= lane.sequences.len())
            {
                return Err(format!("invalid repeat in piece '{}'", piece.id));
            }
        }
    }
    if blocks > MAX_ENTRIES_PER_PACK {
        return Err(format!("{blocks} blocks exceed {MAX_ENTRIES_PER_PACK}"));
    }
    Ok(order)
}

fn parse_extensions(
    root: &toml::map::Map<String, Value>,
    sequence: &[Sequence],
    warnings: &mut Vec<String>,
) -> Result<CatalogExtensions, AudioPackError> {
    let mut known = CatalogExtensions::default();
    let Some(ext_val) = root.get("ext") else {
        return Ok(known);
    };
    let ext_tbl = ext_val
        .as_table()
        .ok_or_else(|| AudioPackError::new("CATALOG_INVALID_FIELD", "[ext] must be a table"))?;
    for (name, val) in ext_tbl {
        let sub = val.as_table().ok_or_else(|| {
            AudioPackError::new(
                "CATALOG_UNSUPPORTED_EXTENSION",
                format!("[ext.{name}] must be a table with required = false"),
            )
        })?;
        match sub.get("required") {
            Some(Value::Boolean(required)) if name == "order" => {
                match parse_order(val, sequence) {
                    Ok(order) => known.order = Some(order),
                    // It is only a hint: without it the pack plays the same music.
                    Err(why) if !required => {
                        warnings.push(format!("ignored invalid [ext.order]: {why}"));
                    }
                    Err(why) => {
                        return Err(AudioPackError::new(
                            "CATALOG_INVALID_FIELD",
                            format!("invalid [ext.order]: {why}"),
                        ));
                    }
                }
            }
            Some(Value::Boolean(false)) => {
                warnings.push(format!("ignored optional extension [ext.{name}]"));
            }
            Some(Value::Boolean(true)) => {
                return Err(AudioPackError::new(
                    "CATALOG_UNSUPPORTED_EXTENSION",
                    format!("required extension [ext.{name}] is not supported"),
                ));
            }
            _ => {
                return Err(AudioPackError::new(
                    "CATALOG_UNSUPPORTED_EXTENSION",
                    format!("[ext.{name}] is missing boolean 'required' key"),
                ));
            }
        }
    }
    Ok(known)
}

fn parse_lanes(root: &toml::map::Map<String, Value>) -> Result<LanesConfig, AudioPackError> {
    let Some(lanes_val) = root.get("lanes") else {
        return Ok(LanesConfig::default());
    };
    let lanes = lanes_val
        .as_table()
        .ok_or_else(|| AudioPackError::new("CATALOG_INVALID_FIELD", "[lanes] must be a table"))?;
    check_allowed_keys(lanes, &["effects"], "[lanes]")?;

    let mut effects = EffectsLaneConfig::default();
    if let Some(eff_val) = lanes.get("effects") {
        let eff = eff_val.as_table().ok_or_else(|| {
            AudioPackError::new("CATALOG_INVALID_FIELD", "[lanes.effects] must be a table")
        })?;
        check_allowed_keys(eff, &["max_simultaneous"], "[lanes.effects]")?;
        let max_sim = opt_i64(
            eff,
            "max_simultaneous",
            i64::from(DEFAULT_EFFECTS_LANE_LIMIT),
            "[lanes.effects]",
        )?;
        if max_sim < 1 {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                "effects max_simultaneous must be >= 1",
            ));
        }
        if max_sim > i64::from(MAX_EFFECTS_LANE_LIMIT) {
            return Err(AudioPackError::new(
                "LIMIT_EXCEEDED",
                format!(
                    "effects max_simultaneous {max_sim} exceeds maximum {MAX_EFFECTS_LANE_LIMIT}"
                ),
            ));
        }
        effects.max_simultaneous = max_sim as u8;
    }

    Ok(LanesConfig { effects })
}

fn parse_conditions(arr_val: Option<&Value>, ctx: &str) -> Result<Vec<Condition>, AudioPackError> {
    let Some(val) = arr_val else {
        return Ok(Vec::new());
    };
    let arr = val.as_array().ok_or_else(|| {
        AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("conditions in {ctx} must be an array"),
        )
    })?;
    if arr.len() > MAX_CONDITIONS_PER_SEQUENCE {
        return Err(AudioPackError::new(
            "LIMIT_EXCEEDED",
            format!(
                "conditions count {} in {ctx} exceeds maximum {MAX_CONDITIONS_PER_SEQUENCE}",
                arr.len()
            ),
        ));
    }
    let mut out = Vec::with_capacity(arr.len());
    for (idx, item) in arr.iter().enumerate() {
        let tbl = item.as_table().ok_or_else(|| {
            AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("condition[{idx}] in {ctx} must be a table"),
            )
        })?;
        check_allowed_keys(tbl, &["expression", "weight"], ctx)?;
        let expression = req_str(tbl, "expression", ctx)?;
        let weight = opt_i64(tbl, "weight", 1, ctx)?;
        if !(1..=8).contains(&weight) {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("condition weight {weight} in {ctx} must be in 1..=8"),
            ));
        }
        out.push(Condition {
            expression,
            weight: weight as u8,
        });
    }
    Ok(out)
}

fn parse_correspondence_points(
    arr_val: Option<&Value>,
    ctx: &str,
) -> Result<Vec<CorrespondencePoint>, AudioPackError> {
    let Some(val) = arr_val else {
        return Ok(Vec::new());
    };
    let arr = val.as_array().ok_or_else(|| {
        AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            format!("correspondence_points in {ctx} must be an array"),
        )
    })?;
    if arr.len() > MAX_CORRESPONDENCE_POINTS {
        return Err(AudioPackError::new(
            "LIMIT_EXCEEDED",
            format!(
                "correspondence_points count {} in {ctx} exceeds maximum {MAX_CORRESPONDENCE_POINTS}",
                arr.len()
            ),
        ));
    }
    let mut out = Vec::with_capacity(arr.len());
    for item in arr {
        let tbl = item.as_table().ok_or_else(|| {
            AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("correspondence point in {ctx} must be a table"),
            )
        })?;
        check_allowed_keys(tbl, &["score_tick", "hd_sample_pos"], ctx)?;
        let tick = req_i64(tbl, "score_tick", ctx)?;
        let pos = req_i64(tbl, "hd_sample_pos", ctx)?;
        if tick < 0 || pos < 0 {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("negative correspondence point in {ctx}"),
            ));
        }
        out.push(CorrespondencePoint {
            score_tick: tick as u64,
            hd_sample_pos: pos as u64,
        });
    }
    Ok(out)
}

fn parse_pieces(root: &toml::map::Map<String, Value>) -> Result<Vec<Piece>, AudioPackError> {
    let Some(val) = root.get("piece") else {
        return Ok(Vec::new());
    };
    let arr = val.as_array().ok_or_else(|| {
        AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            "[[piece]] must be an array of tables",
        )
    })?;
    let mut seen = HashSet::with_capacity(arr.len());
    let mut out = Vec::with_capacity(arr.len());

    for (idx, item) in arr.iter().enumerate() {
        let ctx = format!("piece[{idx}]");
        let tbl = item.as_table().ok_or_else(|| {
            AudioPackError::new("CATALOG_INVALID_FIELD", format!("{ctx} must be a table"))
        })?;
        check_allowed_keys(
            tbl,
            &[
                "id",
                "lane",
                "score_id",
                "parts",
                "priority",
                "crossfade_ms",
                "no_variant",
                "alternatives",
            ],
            &ctx,
        )?;
        let id = req_str(tbl, "id", &ctx)?;
        if !seen.insert(id.clone()) {
            return Err(AudioPackError::new(
                "CATALOG_DUPLICATE_ID",
                format!("duplicate piece id '{id}'"),
            ));
        }
        let lane_raw = req_str(tbl, "lane", &ctx)?;
        let lane = parse_lane(&lane_raw, &ctx)?;
        let score_id = req_str(tbl, "score_id", &ctx)?;

        let priority_i = opt_i64(tbl, "priority", 0, &ctx)?;
        if !(0..=255).contains(&priority_i) {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("priority {priority_i} in {ctx} must be in 0..=255"),
            ));
        }
        let crossfade_i = opt_i64(tbl, "crossfade_ms", 50, &ctx)?;
        if crossfade_i < 0 || crossfade_i > i64::from(u32::MAX) {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("crossfade_ms {crossfade_i} in {ctx} out of range"),
            ));
        }
        let no_variant = match opt_str(tbl, "no_variant", &ctx)? {
            Some(s) => parse_no_variant(&s, &ctx)?,
            None => NoVariantPolicy::HdUnsynced,
        };

        let mut parts = Vec::new();
        if let Some(parts_val) = tbl.get("parts") {
            let p_arr = parts_val.as_array().ok_or_else(|| {
                AudioPackError::new(
                    "CATALOG_INVALID_FIELD",
                    format!("parts in {ctx} must be an array"),
                )
            })?;
            if p_arr.len() > MAX_PARTS_PER_PIECE {
                return Err(AudioPackError::new(
                    "LIMIT_EXCEEDED",
                    format!(
                        "parts count {} in {ctx} exceeds maximum {MAX_PARTS_PER_PIECE}",
                        p_arr.len()
                    ),
                ));
            }
            for p_item in p_arr {
                let p_tbl = p_item.as_table().ok_or_else(|| {
                    AudioPackError::new(
                        "CATALOG_INVALID_FIELD",
                        format!("part in {ctx} must be a table"),
                    )
                })?;
                check_allowed_keys(p_tbl, &["id", "name", "fixed", "independent"], &ctx)?;
                let pid = req_i64(p_tbl, "id", &ctx)?;
                if pid < 0 || pid > i64::from(u32::MAX) {
                    return Err(AudioPackError::new(
                        "CATALOG_INVALID_FIELD",
                        format!("part id {pid} in {ctx} out of range"),
                    ));
                }
                let pname = req_str(p_tbl, "name", &ctx)?;
                let fixed = opt_bool(p_tbl, "fixed", true, &ctx)?;
                let independent = opt_bool(p_tbl, "independent", false, &ctx)?;
                parts.push(Part {
                    id: pid as u32,
                    name: pname,
                    fixed,
                    independent,
                });
            }
        }

        let mut alternatives = Vec::new();
        if let Some(alt_val) = tbl.get("alternatives") {
            let a_arr = alt_val.as_array().ok_or_else(|| {
                AudioPackError::new(
                    "CATALOG_INVALID_FIELD",
                    format!("alternatives in {ctx} must be an array"),
                )
            })?;
            if a_arr.len() > MAX_ALTERNATIVES_PER_ENTRY {
                return Err(AudioPackError::new(
                    "LIMIT_EXCEEDED",
                    format!(
                        "alternatives count {} in {ctx} exceeds maximum {MAX_ALTERNATIVES_PER_ENTRY}",
                        a_arr.len()
                    ),
                ));
            }
            for a_item in a_arr {
                let a_tbl = a_item.as_table().ok_or_else(|| {
                    AudioPackError::new(
                        "CATALOG_INVALID_FIELD",
                        format!("alternative in {ctx} must be a table"),
                    )
                })?;
                check_allowed_keys(a_tbl, &["id", "sequence_id", "conditions"], &ctx)?;
                let aid = req_str(a_tbl, "id", &ctx)?;
                let seq_id = req_str(a_tbl, "sequence_id", &ctx)?;
                let conds = parse_conditions(a_tbl.get("conditions"), &ctx)?;
                alternatives.push(Alternative {
                    id: aid,
                    sequence_id: seq_id,
                    conditions: conds,
                });
            }
        }

        out.push(Piece {
            id,
            lane,
            score_id,
            parts,
            priority: priority_i as u8,
            crossfade_ms: crossfade_i as u32,
            no_variant,
            alternatives,
        });
    }
    Ok(out)
}

fn parse_sequences(root: &toml::map::Map<String, Value>) -> Result<Vec<Sequence>, AudioPackError> {
    let Some(val) = root.get("sequence") else {
        return Ok(Vec::new());
    };
    let arr = val.as_array().ok_or_else(|| {
        AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            "[[sequence]] must be an array of tables",
        )
    })?;
    let mut seen = HashSet::with_capacity(arr.len());
    let mut out = Vec::with_capacity(arr.len());

    for (idx, item) in arr.iter().enumerate() {
        let ctx = format!("sequence[{idx}]");
        let tbl = item.as_table().ok_or_else(|| {
            AudioPackError::new("CATALOG_INVALID_FIELD", format!("{ctx} must be a table"))
        })?;
        check_allowed_keys(
            tbl,
            &[
                "id",
                "piece_id",
                "part_id",
                "score_id",
                "hd_asset_path",
                "fixed",
                "independent",
                "entry_point_samples",
                "fade_in_ms",
                "fade_out_ms",
                "volume_eighth_db",
                "no_variant",
                "conditions",
                "correspondence_points",
                "tempo_variants",
            ],
            &ctx,
        )?;
        let id = req_str(tbl, "id", &ctx)?;
        if !seen.insert(id.clone()) {
            return Err(AudioPackError::new(
                "CATALOG_DUPLICATE_ID",
                format!("duplicate sequence id '{id}'"),
            ));
        }
        let piece_id = opt_str(tbl, "piece_id", &ctx)?;
        let part_id = match tbl.get("part_id") {
            None => None,
            Some(_) => {
                let v = req_i64(tbl, "part_id", &ctx)?;
                if !(0..=i64::from(u32::MAX)).contains(&v) {
                    return Err(AudioPackError::new(
                        "CATALOG_INVALID_FIELD",
                        format!("part_id in {ctx} out of u32 range"),
                    ));
                }
                Some(v as u32)
            }
        };
        let score_id = req_str(tbl, "score_id", &ctx)?;
        let hd_asset_path = match tbl.get("hd_asset_path") {
            None => String::new(),
            Some(v) => v
                .as_str()
                .ok_or_else(|| {
                    AudioPackError::new(
                        "CATALOG_INVALID_FIELD",
                        format!("'hd_asset_path' in {ctx} must be a string"),
                    )
                })?
                .to_owned(),
        };
        let fixed = opt_bool(tbl, "fixed", true, &ctx)?;
        let independent = opt_bool(tbl, "independent", false, &ctx)?;
        let entry_i = opt_i64(tbl, "entry_point_samples", 0, &ctx)?;
        if entry_i < 0 {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("entry_point_samples in {ctx} must be >= 0"),
            ));
        }
        let fade_in_i = opt_i64(tbl, "fade_in_ms", 0, &ctx)?;
        let fade_out_i = opt_i64(tbl, "fade_out_ms", 100, &ctx)?;
        if !(0..=i64::from(u16::MAX)).contains(&fade_in_i)
            || !(0..=i64::from(u16::MAX)).contains(&fade_out_i)
        {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("fade duration in {ctx} out of u16 range"),
            ));
        }
        let vol_i = opt_i64(tbl, "volume_eighth_db", 0, &ctx)?;
        if !(i64::from(i16::MIN)..=i64::from(i16::MAX)).contains(&vol_i) {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("volume_eighth_db in {ctx} out of i16 range"),
            ));
        }
        let no_variant = match opt_str(tbl, "no_variant", &ctx)? {
            Some(s) => parse_no_variant(&s, &ctx)?,
            None => NoVariantPolicy::HdUnsynced,
        };
        let conditions = parse_conditions(tbl.get("conditions"), &ctx)?;
        let correspondence_points =
            parse_correspondence_points(tbl.get("correspondence_points"), &ctx)?;

        let mut tempo_variants = Vec::new();
        if let Some(tv_val) = tbl.get("tempo_variants") {
            let tv_arr = tv_val.as_array().ok_or_else(|| {
                AudioPackError::new(
                    "CATALOG_INVALID_FIELD",
                    format!("tempo_variants in {ctx} must be an array"),
                )
            })?;
            if tv_arr.len() > MAX_TEMPO_VARIANTS_PER_SEQUENCE {
                return Err(AudioPackError::new(
                    "LIMIT_EXCEEDED",
                    format!(
                        "tempo_variants count {} in {ctx} exceeds maximum {MAX_TEMPO_VARIANTS_PER_SEQUENCE}",
                        tv_arr.len()
                    ),
                ));
            }
            for tv_item in tv_arr {
                let tv_tbl = tv_item.as_table().ok_or_else(|| {
                    AudioPackError::new(
                        "CATALOG_INVALID_FIELD",
                        format!("tempo variant in {ctx} must be a table"),
                    )
                })?;
                check_allowed_keys(
                    tv_tbl,
                    &[
                        "id",
                        "hd_asset_path",
                        "ratio_num",
                        "ratio_den",
                        "correspondence_points",
                    ],
                    &ctx,
                )?;
                let tv_id = req_str(tv_tbl, "id", &ctx)?;
                let tv_asset = req_str(tv_tbl, "hd_asset_path", &ctx)?;
                let num = req_i64(tv_tbl, "ratio_num", &ctx)?;
                let den = req_i64(tv_tbl, "ratio_den", &ctx)?;
                if num <= 0 || den <= 0 || num > i64::from(u32::MAX) || den > i64::from(u32::MAX) {
                    return Err(AudioPackError::new(
                        "CROSS_TEMPO_VARIANT_INVALID",
                        format!("tempo variant '{tv_id}' in {ctx} has invalid ratio {num}/{den}"),
                    ));
                }
                let pts = parse_correspondence_points(tv_tbl.get("correspondence_points"), &ctx)?;
                tempo_variants.push(TempoVariant {
                    id: tv_id,
                    hd_asset_path: tv_asset,
                    ratio_num: num as u32,
                    ratio_den: den as u32,
                    correspondence_points: pts,
                });
            }
        }

        out.push(Sequence {
            id,
            piece_id,
            part_id,
            score_id,
            hd_asset_path,
            fixed,
            independent,
            entry_point_samples: entry_i as u64,
            fade_in_ms: fade_in_i as u16,
            fade_out_ms: fade_out_i as u16,
            volume_eighth_db: vol_i as i16,
            no_variant,
            conditions,
            correspondence_points,
            tempo_variants,
        });
    }
    Ok(out)
}

fn parse_soundfonts(
    root: &toml::map::Map<String, Value>,
) -> Result<Vec<SoundFontAssignment>, AudioPackError> {
    let Some(val) = root.get("soundfont") else {
        return Ok(Vec::new());
    };
    let arr = val.as_array().ok_or_else(|| {
        AudioPackError::new(
            "CATALOG_INVALID_FIELD",
            "[[soundfont]] must be an array of tables",
        )
    })?;
    let mut seen = HashSet::with_capacity(arr.len());
    let mut out = Vec::with_capacity(arr.len());
    for (idx, item) in arr.iter().enumerate() {
        let ctx = format!("soundfont[{idx}]");
        let tbl = item.as_table().ok_or_else(|| {
            AudioPackError::new("CATALOG_INVALID_FIELD", format!("{ctx} must be a table"))
        })?;
        check_allowed_keys(
            tbl,
            &[
                "id",
                "instrument_hash",
                "bank",
                "preset",
                "gain_eighth_db",
                "lane",
            ],
            &ctx,
        )?;
        let id = req_str(tbl, "id", &ctx)?;
        if !seen.insert(id.clone()) {
            return Err(AudioPackError::new(
                "CATALOG_DUPLICATE_ID",
                format!("duplicate soundfont id '{id}'"),
            ));
        }
        let hash_raw = req_str(tbl, "instrument_hash", &ctx)?;
        let instrument_hash = parse_hex_u64(&hash_raw, &ctx)?;
        let bank = req_i64(tbl, "bank", &ctx)?;
        let preset = req_i64(tbl, "preset", &ctx)?;
        if !(0..=i64::from(u16::MAX)).contains(&bank)
            || !(0..=i64::from(u16::MAX)).contains(&preset)
        {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("bank/preset in {ctx} out of u16 range"),
            ));
        }
        let gain_i = opt_i64(tbl, "gain_eighth_db", 0, &ctx)?;
        if !(i64::from(i16::MIN)..=i64::from(i16::MAX)).contains(&gain_i) {
            return Err(AudioPackError::new(
                "CATALOG_INVALID_FIELD",
                format!("gain_eighth_db in {ctx} out of i16 range"),
            ));
        }
        let lane = match opt_str(tbl, "lane", &ctx)? {
            Some(s) => parse_lane(&s, &ctx)?,
            None => LaneKind::MainMusic,
        };
        out.push(SoundFontAssignment {
            id,
            instrument_hash,
            bank: bank as u16,
            preset: preset as u16,
            gain_eighth_db: gain_i as i16,
            lane,
        });
    }
    Ok(out)
}

/// Strictly parses `audio/catalog.toml`, validating format version, fields, limits, and extensions.
pub fn parse_catalog_strict(toml_text: &str) -> Result<CatalogParseOutcome, AudioPackError> {
    let val: Value = toml::from_str(toml_text).map_err(|e| {
        AudioPackError::new(
            "CATALOG_PARSE_ERROR",
            format!("failed to parse catalog.toml: {e}"),
        )
    })?;
    let root = val.as_table().ok_or_else(|| {
        AudioPackError::new("CATALOG_PARSE_ERROR", "catalog root must be a TOML table")
    })?;
    check_allowed_keys(
        root,
        &[
            "format",
            "lanes",
            "piece",
            "sequence",
            "unreplaced_score",
            "soundfont",
            "ext",
        ],
        "catalog root",
    )?;

    let mut warnings = Vec::new();
    let format = parse_format_header(root)?;
    let lanes = parse_lanes(root)?;
    let piece = parse_pieces(root)?;
    let sequence = parse_sequences(root)?;
    let ext = parse_extensions(root, &sequence, &mut warnings)?;
    let soundfont = parse_soundfonts(root)?;

    let total_entries = piece.len() + sequence.len();
    if total_entries > MAX_ENTRIES_PER_PACK {
        return Err(AudioPackError::new(
            "LIMIT_EXCEEDED",
            format!(
                "total pieces/sequences {total_entries} exceeds maximum {MAX_ENTRIES_PER_PACK}"
            ),
        ));
    }

    Ok(CatalogParseOutcome {
        catalog: AudioCatalog {
            format,
            lanes,
            piece,
            sequence,
            soundfont,
            ext,
        },
        warnings,
    })
}

/// Rejects legacy packs (`audio_events.toml`, missing `audio/catalog.toml`, or older major version).
pub fn open_catalog_with_legacy_check(
    catalog_toml: Option<&str>,
    has_legacy_audio_events: bool,
) -> Result<CatalogParseOutcome, AudioPackError> {
    let Some(text) = catalog_toml else {
        let detail = if has_legacy_audio_events {
            "pack contains legacy audio_events.toml without audio/catalog.toml; re-bake in AYTHER Lab"
        } else {
            "pack is missing audio/catalog.toml; re-bake in AYTHER Lab"
        };
        return Err(AudioPackError::new(
            "PACK_LEGACY_FORMAT_UNSUPPORTED",
            detail,
        ));
    };
    parse_catalog_strict(text)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// T-FMT-1: unknown version, missing version, and mismatched fingerprint contract.
    #[test]
    fn t_fmt_1_format_header_checks() {
        let missing_ver = r#"
[format]
fingerprint_contract = "ayther-fp-v1"
content_identity = "id1"
"#;
        assert_eq!(
            parse_catalog_strict(missing_ver).unwrap_err().code,
            "FORMAT_MISSING_VERSION"
        );

        let unknown_ver = r#"
[format]
version_major = 3
version_minor = 0
fingerprint_contract = "ayther-fp-v1"
content_identity = "id1"
"#;
        assert_eq!(
            parse_catalog_strict(unknown_ver).unwrap_err().code,
            "FORMAT_UNSUPPORTED_VERSION"
        );

        let bad_fp = r#"
[format]
version_major = 2
version_minor = 0
fingerprint_contract = "ayther-fp-v0"
content_identity = "id1"
"#;
        assert_eq!(
            parse_catalog_strict(bad_fp).unwrap_err().code,
            "FORMAT_FINGERPRINT_MISMATCH"
        );
    }

    /// T-FMT-2: full catalog read and malformed piece/sequence rejection.
    #[test]
    fn t_fmt_2_piece_and_sequence_validation() {
        let valid = r#"
[format]
version_major = 2
version_minor = 0
fingerprint_contract = "ayther-fp-v1"
content_identity = "id-full"

[[piece]]
id = "boss"
lane = "main_music"
score_id = "s_boss"
priority = 10
crossfade_ms = 50
no_variant = "original"
parts = [{ id = 1, name = "Lead", fixed = true, independent = false }]
alternatives = [{ id = "alt1", sequence_id = "seq_alt", conditions = [{ expression = "mem.u8(0x10) == 1", weight = 3 }] }]

[[sequence]]
id = "seq_main"
piece_id = "boss"
score_id = "s_boss"
hd_asset_path = "audio/boss.ogg"
fixed = true
independent = false
entry_point_samples = 441
fade_in_ms = 5
fade_out_ms = 100
volume_eighth_db = -8
no_variant = "original"
conditions = [{ expression = "mem.u8(0x20) > 0", weight = 2 }]
correspondence_points = [{ score_tick = 0, hd_sample_pos = 0 }]
tempo_variants = [{ id = "fast", hd_asset_path = "audio/boss_fast.ogg", ratio_num = 125, ratio_den = 100, correspondence_points = [] }]
"#;
        let out = parse_catalog_strict(valid).expect("valid catalog must parse");
        assert_eq!(out.catalog.piece.len(), 1);
        assert_eq!(out.catalog.sequence.len(), 1);

        let bad_weight = valid.replace("weight = 2", "weight = 9");
        assert_eq!(
            parse_catalog_strict(&bad_weight).unwrap_err().code,
            "CATALOG_INVALID_FIELD"
        );

        let bad_lane = valid.replace("lane = \"main_music\"", "lane = \"unknown\"");
        assert_eq!(
            parse_catalog_strict(&bad_lane).unwrap_err().code,
            "CATALOG_INVALID_FIELD"
        );
    }

    /// T-FMT-3: soundfont and [lanes.effects] 1..=32.
    #[test]
    fn t_fmt_3_soundfont_and_effects_limit() {
        let base = r#"
[format]
version_major = 2
version_minor = 0
fingerprint_contract = "ayther-fp-v1"
content_identity = "id-lanes"

[lanes.effects]
max_simultaneous = 32

[[soundfont]]
id = "sf1"
instrument_hash = "0x123456789abcdef0"
bank = 0
preset = 12
gain_eighth_db = 4
lane = "effects"
"#;
        let ok = parse_catalog_strict(base).expect("max_simultaneous=32 must succeed");
        assert_eq!(ok.catalog.lanes.effects.max_simultaneous, 32);
        assert_eq!(ok.catalog.soundfont.len(), 1);

        let zero_limit = base.replace("max_simultaneous = 32", "max_simultaneous = 0");
        assert_eq!(
            parse_catalog_strict(&zero_limit).unwrap_err().code,
            "CATALOG_INVALID_FIELD"
        );

        let over_limit = base.replace("max_simultaneous = 32", "max_simultaneous = 33");
        assert_eq!(
            parse_catalog_strict(&over_limit).unwrap_err().code,
            "LIMIT_EXCEEDED"
        );
    }

    /// T-FMT-4: unknown keys rejected; [ext.*] optional ignored with warning; required rejected.
    #[test]
    fn t_fmt_4_optional_fields_and_extensions() {
        let unknown_key = r#"
[format]
version_major = 2
version_minor = 0
fingerprint_contract = "ayther-fp-v1"
content_identity = "id-ext"
extra_unknown = 1
"#;
        assert_eq!(
            parse_catalog_strict(unknown_key).unwrap_err().code,
            "CATALOG_UNKNOWN_KEY"
        );

        let opt_ext = r#"
[format]
version_major = 2
version_minor = 0
fingerprint_contract = "ayther-fp-v1"
content_identity = "id-ext"

[ext.future_feature]
required = false
param = 42
"#;
        let out = parse_catalog_strict(opt_ext).expect("optional ext must succeed");
        assert_eq!(out.warnings.len(), 1);

        let req_ext = opt_ext.replace("required = false", "required = true");
        assert_eq!(
            parse_catalog_strict(&req_ext).unwrap_err().code,
            "CATALOG_UNSUPPORTED_EXTENSION"
        );

        let missing_req_ext = opt_ext.replace("required = false\n", "");
        assert_eq!(
            parse_catalog_strict(&missing_req_ext).unwrap_err().code,
            "CATALOG_UNSUPPORTED_EXTENSION"
        );
    }

    /// `[ext.order]` is read back; an invalid one is a warning, not an error,
    /// unless it is required.
    #[test]
    fn order_extension_is_read_or_ignored() {
        let seq = |id: &str| {
            format!("[[sequence]]\nid = \"{id}\"\nscore_id = \"s\"\nhd_asset_path = \"\"\n")
        };
        let base = format!(
            "[format]\nversion_major = 2\nversion_minor = 0\n\
             fingerprint_contract = \"ayther-fp-v1\"\ncontent_identity = \"o\"\n{}{}",
            seq("a"),
            seq("b")
        );
        let with = |lanes: &str| {
            format!(
                "{base}[ext.order]\nrequired = false\n[[ext.order.piece]]\nid = \"p\"\nlanes = [{lanes}]\n"
            )
        };
        let good =
            with("{ sequences = [\"a\", \"b\", \"b\"], repeat = [1, 2] }, { sequences = [] }");
        let out = parse_catalog_strict(&good).expect("valid order");
        assert!(out.warnings.is_empty());
        let order = out.catalog.ext.order.as_ref().expect("order read");
        assert_eq!(order.piece[0].lanes[0].sequences, ["a", "b", "b"]);
        assert_eq!(order.piece[0].lanes[0].repeat, Some([1, 2]));
        let text = crate::audio_pack::write_catalog_toml(&out.catalog).expect("write");
        assert_eq!(parse_catalog_strict(&text).expect("again"), out);

        for bad in [
            "{ sequences = [\"zz\"] }",
            "{ sequences = [\"a\"], repeat = [0, 1] }",
            "{ sequences = [\"a\"] }, { sequences = [\"a\"] }",
            "{ sequences = 3 }",
        ] {
            let out = parse_catalog_strict(&with(bad)).expect("a hint never rejects a pack");
            assert_eq!(out.warnings.len(), 1, "{bad}");
            assert!(out.catalog.ext.order.is_none());
            let must = with(bad).replace("required = false", "required = true");
            assert_eq!(
                parse_catalog_strict(&must).unwrap_err().code,
                "CATALOG_INVALID_FIELD"
            );
        }
    }

    /// T-FMT-8: legacy pack (audio_events.toml, missing catalog, or major v1) rejected.
    #[test]
    fn t_fmt_8_legacy_packs_rejected() {
        assert_eq!(
            open_catalog_with_legacy_check(None, true).unwrap_err().code,
            "PACK_LEGACY_FORMAT_UNSUPPORTED"
        );
        assert_eq!(
            open_catalog_with_legacy_check(None, false)
                .unwrap_err()
                .code,
            "PACK_LEGACY_FORMAT_UNSUPPORTED"
        );
        let v1 = r#"
[format]
version_major = 1
version_minor = 0
fingerprint_contract = "ayther-fp-v1"
content_identity = "legacy"
"#;
        assert_eq!(
            open_catalog_with_legacy_check(Some(v1), false)
                .unwrap_err()
                .code,
            "PACK_LEGACY_FORMAT_UNSUPPORTED"
        );
    }

    #[test]
    fn catalog_error_branches_and_helper_validation() {
        let base = r#"
[format]
version_major = 2
version_minor = 0
fingerprint_contract = "ayther-fp-v1"
content_identity = "game-id"

[[piece]]
id = "p1"
score_id = "s1"
lane = "main_music"
parts = [{ id = 1, name = "lead", fixed = true, independent = false }]

[[sequence]]
id = "seq1"
piece_id = "p1"
score_id = "s1"
hd_asset_path = "audio/p1.ogg"
no_variant = "hd_unsynced"
"#;
        // 1. Format header errors
        for bad in [
            base.replace("version_major = 2", "version_major = \"2\""),
            base.replace("version_minor = 0", "version_minor = \"0\""),
            base.replace("version_minor = 0\n", ""),
            base.replace("content_identity = \"game-id\"", "content_identity = \"\""),
            base.replace(
                "fingerprint_contract = \"ayther-fp-v1\"",
                "fingerprint_contract = \"bad\"",
            ),
            base.replace("version_minor = 0", "version_minor = 99"),
        ] {
            assert!(parse_catalog_strict(&bad).is_err());
        }

        // 2. Field helper errors: empty/non-string/missing, non-bool, non-int, bad no_variant
        for bad in [
            base.replace("id = \"p1\"", "id = \"\""),
            base.replace("id = \"p1\"", "id = 123"),
            base.replace("id = \"p1\"\n", ""),
            base.replace("piece_id = \"p1\"", "piece_id = \"\""),
            base.replace("fixed = true", "fixed = \"yes\""),
            base.replace("id = 1,", "id = \"1\","),
            base.replace(
                "no_variant = \"hd_unsynced\"",
                "no_variant = \"bad_policy\"",
            ),
            format!("{base}extra_unknown = 1\n"),
        ] {
            assert!(parse_catalog_strict(&bad).is_err());
        }

        // 2b. part_id: an integer in u32 range, kept on the Sequence.
        let with_part = base.replace("piece_id = \"p1\"\n", "piece_id = \"p1\"\npart_id = 1\n");
        let parsed = parse_catalog_strict(&with_part).expect("part_id parses");
        assert_eq!(parsed.catalog.sequence[0].part_id, Some(1));
        assert_eq!(
            parse_catalog_strict(base).unwrap().catalog.sequence[0].part_id,
            None
        );
        for bad in ["part_id = \"1\"", "part_id = -1", "part_id = 4294967296"] {
            let text = base.replace(
                "piece_id = \"p1\"\n",
                &format!("piece_id = \"p1\"\n{bad}\n"),
            );
            assert_eq!(
                parse_catalog_strict(&text).unwrap_err().code,
                "CATALOG_INVALID_FIELD"
            );
        }

        // 3. Conditions & correspondence_points error branches
        let bad_cond_arr = format!("{base}conditions = \"not_array\"\n");
        assert!(parse_catalog_strict(&bad_cond_arr).is_err());

        let bad_cond_item = format!("{base}conditions = [123]\n");
        assert!(parse_catalog_strict(&bad_cond_item).is_err());

        let bad_cond_weight =
            format!("{base}conditions = [{{ expression = \"hp > 0\", weight = 99 }}]\n");
        assert!(parse_catalog_strict(&bad_cond_weight).is_err());

        let bad_corr_arr = format!("{base}correspondence_points = \"not_array\"\n");
        assert!(parse_catalog_strict(&bad_corr_arr).is_err());

        let bad_corr_item = format!("{base}correspondence_points = [123]\n");
        assert!(parse_catalog_strict(&bad_corr_item).is_err());

        let neg_corr =
            format!("{base}correspondence_points = [{{ score_tick = -1, hd_sample_pos = 0 }}]\n");
        assert!(parse_catalog_strict(&neg_corr).is_err());

        // 4. parse_hex_u64 invalid
        assert!(parse_hex_u64("0xZZZ", "ctx").is_err());
        assert_eq!(parse_hex_u64("0x1a", "ctx").unwrap(), 0x1a);
    }
}
