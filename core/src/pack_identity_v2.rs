//! Identity contract 2 validation of a pack's recognition elements (spec 014,
//! PT-6, plan 2.2, R-23).
//!
//! A pack whose manifest declares `[identity] contract = 2` is recognized
//! with the v2 rules. The Engine rejects such a pack, whoever baked it, when
//! one of its Drawings (`[[set]]` of `elements.toml` / `plane_sets.toml`) or
//! Poses (`[[pose]]` of `pose_substitutions.toml`) breaks one of them:
//!
//! | Code | When |
//! | --- | --- |
//! | `pack.identity.quorum_out_of_range` | a `quorum_pct` outside 50–100 (RF-4.5) |
//! | `pack.identity.all_transparent` | every member is transparent (RF-2.3, CL-1) |
//! | `pack.identity.indistinguishable` | two elements indistinguishable by R-15 (RF-2.3) |
//! | `pack.identity.legacy_set` | an element of the v1 model, such as a sprite set without positions (R-13) |
//! | `pack.limit.members` | more than 512 members in one element (RNF-2) |
//! | `pack.limit.elements` | more than 8192 elements in the pack (D-16) |
//!
//! All six are compatibility errors: they block the load (R-23,
//! [`crate::pack_validate::affects_compatibility`]). The report message is a
//! technical English text naming the elements; [`localized_identity_message`]
//! gives the user-facing text in English and Spanish (RNF-7).
//!
//! **Indistinguishable (R-15).** Two elements are indistinguishable when,
//! under the rules the Engine applies to them, their significant members
//! coincide in content, relative position and flip. Drawings must also share
//! plane and rank; their palettes count unless either is palette free, and a
//! mirrored arrangement counts if either allows the mirror. Poses compare
//! without palette and in their four orientations (R-8, R-9). Each element is
//! reduced to a normalized signature per orientation, so the check is a hash
//! lookup per element instead of a comparison of every pair (IR-6.05).

use crate::audio_pack::l10n::PackLocale;
use crate::identity_v2::plane_cell_content_hash_v2;
use std::collections::HashMap;
use std::ffi::CStr;

/// A `quorum_pct` outside 50–100 (RF-4.5, RF-16.8).
pub const CODE_QUORUM_OUT_OF_RANGE: &str = "pack.identity.quorum_out_of_range";
/// An element whose members are all transparent (RF-2.3, CL-1).
pub const CODE_ALL_TRANSPARENT: &str = "pack.identity.all_transparent";
/// Two elements indistinguishable according to R-15 (RF-2.3, CL-3).
pub const CODE_INDISTINGUISHABLE: &str = "pack.identity.indistinguishable";
/// An element of the v1 model in a contract 2 pack (RF-2.4, RF-9.1, R-13).
pub const CODE_LEGACY_SET: &str = "pack.identity.legacy_set";
/// An element with more than [`MAX_MEMBERS_PER_ELEMENT`] members (RNF-2).
pub const CODE_LIMIT_MEMBERS: &str = "pack.limit.members";
/// A pack with more than [`MAX_ELEMENTS_PER_PACK`] elements (D-16).
pub const CODE_LIMIT_ELEMENTS: &str = "pack.limit.elements";

/// The six validation codes of the identity contract 2.
pub const IDENTITY_V2_CODES: [&str; 6] = [
    CODE_QUORUM_OUT_OF_RANGE,
    CODE_ALL_TRANSPARENT,
    CODE_INDISTINGUISHABLE,
    CODE_LEGACY_SET,
    CODE_LIMIT_MEMBERS,
    CODE_LIMIT_ELEMENTS,
];

/// Members allowed in one element (RNF-2).
pub const MAX_MEMBERS_PER_ELEMENT: usize = 512;
/// Recognition elements (Drawings and Poses) allowed in one pack (D-16).
pub const MAX_ELEMENTS_PER_PACK: usize = 8192;
/// Lowest accepted `quorum_pct` (RF-4.5).
pub const QUORUM_PCT_MIN: i64 = 50;
/// Highest accepted `quorum_pct` (RF-4.5).
pub const QUORUM_PCT_MAX: i64 = 100;
/// `quorum_pct` when the element does not declare it (plan 2.2).
pub const QUORUM_PCT_DEFAULT: i64 = 90;
/// Rank of every Drawing (R-6).
pub const DRAWING_RANK: u8 = 2;
/// Rank of a Pose that does not declare one (R-6).
pub const POSE_RANK_DEFAULT: u8 = 3;

/// One finding of the identity contract 2 validation.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct IdentityFinding {
    /// One of [`IDENTITY_V2_CODES`].
    pub code: &'static str,
    /// Technical English text that names the elements involved.
    pub message: String,
}

/// One cell of a v2 Drawing: content without palette, offset in cells,
/// palette and flips (RF-12.1, RF-13.1).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CellMemberV2 {
    /// `ayther_plane_cell_content_hash_v2` of the cell pattern.
    pub content: u64,
    /// Column offset, in cells.
    pub cx: i16,
    /// Row offset, in cells.
    pub cy: i16,
    /// Palette line, 0..=3.
    pub palette: u8,
    /// Flip bits: bit 0 = horizontal, bit 1 = vertical.
    pub flips: u8,
}

/// A v2 Drawing as the pack declares it.
#[derive(Debug, Clone, PartialEq)]
pub struct DrawingElementV2 {
    /// Element id.
    pub id: u64,
    /// Plane: 0 = A, 1 = B, 2 = Window.
    pub plane: u8,
    /// Rank (R-6); every Drawing has [`DRAWING_RANK`].
    pub rank: u8,
    /// `quorum_pct` as declared, or `None` when absent.
    pub quorum_pct: Option<toml::Value>,
    /// `palette_free` (RF-12.3).
    pub palette_free: bool,
    /// `mirror` (RF-13.3).
    pub mirror: bool,
    /// Members in pack order.
    pub members: Vec<CellMemberV2>,
}

/// One sprite of a v2 Pose: flip-invariant hash, size, offset and flips.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SpriteMemberV2 {
    /// `ayther_sprite_pattern_hash_v2` of the sprite.
    pub hash: u64,
    /// Width in tiles, 1..=4.
    pub w_tiles: u8,
    /// Height in tiles, 1..=4.
    pub h_tiles: u8,
    /// Horizontal offset from the Pose origin, in pixels.
    pub dx: i16,
    /// Vertical offset from the Pose origin, in pixels.
    pub dy: i16,
    /// Flip bits: bit 0 = horizontal, bit 1 = vertical.
    pub flips: u8,
    /// Transparent member (R-3): excused, never significant.
    pub transparent: bool,
}

/// A v2 Pose as the pack declares it.
#[derive(Debug, Clone, PartialEq)]
pub struct PoseElementV2 {
    /// Element id (its 1-based position when the entry has none).
    pub id: u64,
    /// Rank (R-6): 3 = Pose, 4 = Keyframe.
    pub rank: u8,
    /// `quorum_pct` as declared, or `None` when absent.
    pub quorum_pct: Option<toml::Value>,
    /// Members in pack order.
    pub members: Vec<SpriteMemberV2>,
}

/// The recognition elements of a contract 2 pack and what could not be read
/// as one of them.
#[derive(Debug, Default, Clone)]
pub struct IdentityCatalogV2 {
    /// The `[[set]]` entries.
    pub drawings: Vec<DrawingElementV2>,
    /// The `[[pose]]` entries with v2 `members`.
    pub poses: Vec<PoseElementV2>,
    /// Entries that are not v2 elements (R-13).
    pub legacy: Vec<IdentityFinding>,
}

impl IdentityCatalogV2 {
    /// Every recognition entry of the pack, v2 or legacy (D-16 counts them all).
    pub fn element_count(&self) -> usize {
        self.drawings.len() + self.poses.len() + self.legacy.len()
    }
}

fn parse_hex_id(value: Option<&toml::Value>) -> Option<u64> {
    match value? {
        toml::Value::String(s) => {
            let t = s.trim();
            let digits = t
                .strip_prefix("0x")
                .or_else(|| t.strip_prefix("0X"))
                .unwrap_or(t);
            u64::from_str_radix(digits, 16).ok()
        }
        toml::Value::Integer(i) => u64::try_from(*i).ok(),
        _ => None,
    }
}

fn parse_u64_hex(token: &str) -> Option<u64> {
    let t = token.trim();
    let digits = t
        .strip_prefix("0x")
        .or_else(|| t.strip_prefix("0X"))
        .unwrap_or(t);
    u64::from_str_radix(digits, 16).ok()
}

fn parse_pair<T: std::str::FromStr>(token: &str) -> Option<(T, T)> {
    let (a, b) = token.split_once(',')?;
    Some((a.trim().parse().ok()?, b.trim().parse().ok()?))
}

/// Parses the contract 2 `tiles`: `"0xcontent:cx,cy:palette:flips|…"`.
pub fn parse_drawing_tiles_v2(tiles: &str) -> Option<Vec<CellMemberV2>> {
    let mut out = Vec::new();
    for member in tiles.split('|') {
        let mut fields = member.split(':');
        let content = parse_u64_hex(fields.next()?)?;
        let (cx, cy) = parse_pair::<i16>(fields.next()?)?;
        let palette: u8 = fields.next()?.trim().parse().ok()?;
        let flips: u8 = fields.next()?.trim().parse().ok()?;
        if fields.next().is_some() || palette > 3 || flips > 3 {
            return None;
        }
        out.push(CellMemberV2 {
            content,
            cx,
            cy,
            palette,
            flips,
        });
    }
    (!out.is_empty()).then_some(out)
}

/// Parses the contract 2 Pose `members`: `"0xhash:w,h:dx,dy:flags|…"`, flags
/// bit 0 = H flip, bit 1 = V flip, bit 2 = transparent.
pub fn parse_pose_members_v2(members: &str) -> Option<Vec<SpriteMemberV2>> {
    let mut out = Vec::new();
    for member in members.split('|') {
        let mut fields = member.split(':');
        let hash = parse_u64_hex(fields.next()?)?;
        let (w_tiles, h_tiles) = parse_pair::<u8>(fields.next()?)?;
        let (dx, dy) = parse_pair::<i16>(fields.next()?)?;
        let flags: u8 = fields.next()?.trim().parse().ok()?;
        if fields.next().is_some()
            || !(1..=4).contains(&w_tiles)
            || !(1..=4).contains(&h_tiles)
            || flags > 7
        {
            return None;
        }
        out.push(SpriteMemberV2 {
            hash,
            w_tiles,
            h_tiles,
            dx,
            dy,
            flips: flags & 3,
            transparent: flags & 4 != 0,
        });
    }
    (!out.is_empty()).then_some(out)
}

fn entries<'a>(doc: &'a toml::Value, key: &str) -> impl Iterator<Item = &'a toml::Value> {
    doc.get(key)
        .and_then(toml::Value::as_array)
        .into_iter()
        .flatten()
}

/// Reads the recognition elements of a contract 2 pack. `drawings` is the
/// document with the `[[set]]` entries (`elements.toml`, or `plane_sets.toml`
/// in a pack without it) and `poses` is `pose_substitutions.toml`; a missing
/// or unreadable document contributes nothing (`catalog.malformed` reports
/// the syntax error).
pub fn read_identity_catalog_v2(drawings: Option<&str>, poses: Option<&str>) -> IdentityCatalogV2 {
    let mut out = IdentityCatalogV2::default();
    if let Some(doc) = drawings.and_then(|t| toml::from_str::<toml::Value>(t).ok()) {
        for (index, set) in entries(&doc, "set").enumerate() {
            let id = parse_hex_id(set.get("id")).unwrap_or(0);
            let tiles = set.get("tiles").and_then(toml::Value::as_str).unwrap_or("");
            let Some(members) = parse_drawing_tiles_v2(tiles) else {
                out.legacy.push(IdentityFinding {
                    code: CODE_LEGACY_SET,
                    message: format!(
                        "Drawing #{} (id 0x{id:016x}) has no contract 2 members: its `tiles` \
                         is not \"0xcontent:cx,cy:palette:flips|…\"; re-bake it as v2",
                        index + 1
                    ),
                });
                continue;
            };
            let flag = |key: &str| set.get(key).and_then(toml::Value::as_bool).unwrap_or(false);
            out.drawings.push(DrawingElementV2 {
                id,
                plane: set
                    .get("plane")
                    .and_then(toml::Value::as_integer)
                    .and_then(|p| u8::try_from(p).ok())
                    .unwrap_or(0),
                rank: DRAWING_RANK,
                quorum_pct: set.get("quorum_pct").cloned(),
                palette_free: flag("palette_free"),
                mirror: flag("mirror"),
                members,
            });
        }
    }
    if let Some(doc) = poses.and_then(|t| toml::from_str::<toml::Value>(t).ok()) {
        for (index, pose) in entries(&doc, "pose").enumerate() {
            let position = index as u64 + 1;
            let id = parse_hex_id(pose.get("id")).unwrap_or(position);
            let members = pose.get("members").and_then(toml::Value::as_str);
            let Some(members) = members.and_then(parse_pose_members_v2) else {
                let what = if members.is_some() {
                    "its `members` is not \"0xhash:w,h:dx,dy:flags|…\""
                } else if pose.get("rel").is_some() {
                    "it has v1 `hashes` and `rel` but no v2 `members`"
                } else {
                    "it is a sprite set without relative positions"
                };
                out.legacy.push(IdentityFinding {
                    code: CODE_LEGACY_SET,
                    message: format!(
                        "Pose #{position} (id 0x{id:016x}) is not a contract 2 Pose: {what}; \
                         convert it into a Pose from its source take"
                    ),
                });
                continue;
            };
            out.poses.push(PoseElementV2 {
                id,
                rank: pose
                    .get("rank")
                    .and_then(toml::Value::as_integer)
                    .and_then(|r| u8::try_from(r).ok())
                    .unwrap_or(POSE_RANK_DEFAULT),
                quorum_pct: pose.get("quorum_pct").cloned(),
                members,
            });
        }
    }
    out
}

/// `ayther_plane_cell_content_hash_v2` of an empty pattern (R-3, DT-4).
pub fn transparent_cell_content_v2() -> u64 {
    plane_cell_content_hash_v2(&[0u8; 32])
}

// -- normalized signatures (IR-6.05) ----------------------------------------

fn mix(h: u64, v: u64) -> u64 {
    // splitmix64 finalizer over the running state: order-dependent and well
    // spread, so sorted member lists of different elements rarely collide.
    let mut z = h ^ v.wrapping_add(0x9e37_79b9_7f4a_7c15);
    z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    z ^ (z >> 31)
}

/// One member reduced to what R-15 compares, in a comparable tuple:
/// (x, y, content, size, flips, palette).
type MemberKey = (i32, i32, u64, u16, u8, u8);

/// Hashes the members after moving their top-left corner to the origin and
/// sorting them; `with_palette` decides whether the palette takes part.
fn signature(mut members: Vec<MemberKey>, with_palette: bool) -> u64 {
    let min_x = members.iter().map(|m| m.0).min().unwrap_or(0);
    let min_y = members.iter().map(|m| m.1).min().unwrap_or(0);
    for m in &mut members {
        m.0 -= min_x;
        m.1 -= min_y;
        if !with_palette {
            m.5 = 0;
        }
    }
    members.sort_unstable();
    let mut h = mix(0, members.len() as u64);
    for (x, y, content, size, flips, palette) in members {
        h = mix(h, (x as u32 as u64) << 32 | y as u32 as u64);
        h = mix(h, content);
        h = mix(
            h,
            (size as u64) << 16 | (flips as u64) << 8 | palette as u64,
        );
    }
    h
}

/// The Drawing's significant members, as they appear and mirrored
/// horizontally (the only mirror a Drawing allows, RF-13.3).
fn drawing_member_keys(d: &DrawingElementV2, transparent: u64, mirrored: bool) -> Vec<MemberKey> {
    d.members
        .iter()
        .filter(|m| m.content != transparent)
        .map(|m| {
            let x = if mirrored {
                -(m.cx as i32)
            } else {
                m.cx as i32
            };
            let flips = if mirrored { m.flips ^ 1 } else { m.flips };
            (x, m.cy as i32, m.content, 0, flips, m.palette)
        })
        .collect()
}

/// The Pose's significant members in one of its four orientations (R-9):
/// bit 0 mirrors horizontally, bit 1 vertically.
fn pose_member_keys(p: &PoseElementV2, orientation: u8) -> Vec<MemberKey> {
    p.members
        .iter()
        .filter(|m| !m.transparent)
        .map(|m| {
            let w = m.w_tiles as i32 * 8;
            let h = m.h_tiles as i32 * 8;
            let x = if orientation & 1 != 0 {
                -(m.dx as i32 + w)
            } else {
                m.dx as i32
            };
            let y = if orientation & 2 != 0 {
                -(m.dy as i32 + h)
            } else {
                m.dy as i32
            };
            let size = (m.w_tiles as u16) << 8 | m.h_tiles as u16;
            (x, y, m.hash, size, m.flips ^ orientation, 0)
        })
        .collect()
}

#[derive(Clone, Copy)]
struct DrawingSignature {
    /// Without palette / with palette, as it appears.
    plain: (u64, u64),
    /// Without palette / with palette, mirrored.
    mirrored: (u64, u64),
}

// -- validation --------------------------------------------------------------

fn quorum_finding(kind: &str, id: u64, value: &Option<toml::Value>) -> Option<IdentityFinding> {
    let value = value.as_ref()?;
    let ok = value
        .as_integer()
        .is_some_and(|v| (QUORUM_PCT_MIN..=QUORUM_PCT_MAX).contains(&v));
    (!ok).then(|| IdentityFinding {
        code: CODE_QUORUM_OUT_OF_RANGE,
        message: format!(
            "{kind} 0x{id:016x} declares quorum_pct = {value}; it must be an integer from \
             {QUORUM_PCT_MIN} to {QUORUM_PCT_MAX}"
        ),
    })
}

fn members_finding(kind: &str, id: u64, n: usize) -> Option<IdentityFinding> {
    (n > MAX_MEMBERS_PER_ELEMENT).then(|| IdentityFinding {
        code: CODE_LIMIT_MEMBERS,
        message: format!(
            "{kind} 0x{id:016x} has {n} members; the limit is {MAX_MEMBERS_PER_ELEMENT}"
        ),
    })
}

fn transparent_finding(kind: &str, id: u64) -> IdentityFinding {
    IdentityFinding {
        code: CODE_ALL_TRANSPARENT,
        message: format!(
            "{kind} 0x{id:016x} has only transparent members: nothing can recognize it"
        ),
    }
}

/// Validates the recognition elements of a contract 2 pack (RF-16.8): every
/// finding is an error that blocks the load.
pub fn validate_identity_catalog_v2(catalog: &IdentityCatalogV2) -> Vec<IdentityFinding> {
    let mut out = catalog.legacy.clone();
    let total = catalog.element_count();
    if total > MAX_ELEMENTS_PER_PACK {
        out.push(IdentityFinding {
            code: CODE_LIMIT_ELEMENTS,
            message: format!(
                "the pack has {total} recognition elements; the limit is {MAX_ELEMENTS_PER_PACK}"
            ),
        });
    }
    let transparent = transparent_cell_content_v2();

    // Drawings: per-element rules, then R-15 through their signatures.
    let mut drawing_sigs: Vec<Option<DrawingSignature>> =
        Vec::with_capacity(catalog.drawings.len());
    for d in &catalog.drawings {
        out.extend(quorum_finding("Drawing", d.id, &d.quorum_pct));
        out.extend(members_finding("Drawing", d.id, d.members.len()));
        let plain = drawing_member_keys(d, transparent, false);
        if plain.is_empty() {
            out.push(transparent_finding("Drawing", d.id));
            drawing_sigs.push(None);
            continue;
        }
        let mirrored = drawing_member_keys(d, transparent, true);
        drawing_sigs.push(Some(DrawingSignature {
            plain: (signature(plain.clone(), false), signature(plain, true)),
            mirrored: (
                signature(mirrored.clone(), false),
                signature(mirrored, true),
            ),
        }));
    }
    // Earlier Drawings by their palette-free signature as they appear, and,
    // for those that allow the mirror, as they appear mirrored.
    let mut by_plain: HashMap<u64, Vec<usize>> = HashMap::new();
    let mut by_mirrored: HashMap<u64, Vec<usize>> = HashMap::new();
    for (j, sig_j) in drawing_sigs.iter().enumerate() {
        let Some(sig_j) = sig_j else { continue };
        let dj = &catalog.drawings[j];
        // (earlier element, its palette key, the palette key of `j` it faces)
        let mut candidates: Vec<(usize, u64, u64)> = Vec::new();
        for &i in by_plain.get(&sig_j.plain.0).into_iter().flatten() {
            let si = drawing_sigs[i].expect("indexed Drawings have a signature");
            candidates.push((i, si.plain.1, sig_j.plain.1));
        }
        if dj.mirror {
            for &i in by_plain.get(&sig_j.mirrored.0).into_iter().flatten() {
                let si = drawing_sigs[i].expect("indexed Drawings have a signature");
                candidates.push((i, si.plain.1, sig_j.mirrored.1));
            }
        }
        for &i in by_mirrored.get(&sig_j.plain.0).into_iter().flatten() {
            let si = drawing_sigs[i].expect("indexed Drawings have a signature");
            candidates.push((i, si.mirrored.1, sig_j.plain.1));
        }
        let twin = candidates.into_iter().find(|&(i, key_i, key_j)| {
            let di = &catalog.drawings[i];
            di.plane == dj.plane
                && di.rank == dj.rank
                && (di.palette_free || dj.palette_free || key_i == key_j)
        });
        if let Some((i, _, _)) = twin {
            let di = &catalog.drawings[i];
            out.push(IdentityFinding {
                code: CODE_INDISTINGUISHABLE,
                message: format!(
                    "Drawing 0x{:016x} is indistinguishable from Drawing 0x{:016x}: same \
                     significant members, relative positions and flips on plane {} (R-15)",
                    dj.id, di.id, dj.plane
                ),
            });
        }
        by_plain.entry(sig_j.plain.0).or_default().push(j);
        if dj.mirror {
            by_mirrored.entry(sig_j.mirrored.0).or_default().push(j);
        }
    }

    // Poses: always in their four orientations and without palette, so the
    // smallest of the four signatures identifies the arrangement.
    let mut pose_by_sig: HashMap<u64, usize> = HashMap::new();
    for (j, p) in catalog.poses.iter().enumerate() {
        out.extend(quorum_finding("Pose", p.id, &p.quorum_pct));
        out.extend(members_finding("Pose", p.id, p.members.len()));
        if p.members.iter().all(|m| m.transparent) {
            out.push(transparent_finding("Pose", p.id));
            continue;
        }
        let canonical = (0..4u8)
            .map(|o| signature(pose_member_keys(p, o), false))
            .min()
            .expect("four orientations");
        if let Some(&i) = pose_by_sig.get(&canonical) {
            out.push(IdentityFinding {
                code: CODE_INDISTINGUISHABLE,
                message: format!(
                    "Pose 0x{:016x} is indistinguishable from Pose 0x{:016x}: same significant \
                     members, relative positions and flips in one of the four orientations (R-15)",
                    p.id, catalog.poses[i].id
                ),
            });
        } else {
            pose_by_sig.insert(canonical, j);
        }
    }
    out
}

/// Reads and validates the recognition elements of a contract 2 pack in one
/// call (see [`read_identity_catalog_v2`]).
pub fn validate_identity_v2(drawings: Option<&str>, poses: Option<&str>) -> Vec<IdentityFinding> {
    validate_identity_catalog_v2(&read_identity_catalog_v2(drawings, poses))
}

// -- localization (RNF-7, IR-6.09) -------------------------------------------

/// The user-facing text of an identity contract 2 code, NUL-terminated for
/// the C ABI. `None` for any other code.
pub fn localized_identity_message_c(code: &str, locale: PackLocale) -> Option<&'static CStr> {
    Some(match (code, locale) {
        (CODE_QUORUM_OUT_OF_RANGE, PackLocale::En) => {
            c"An element's quorum threshold is outside 50-100 %. Set it between 50 and 100 and bake again."
        }
        (CODE_QUORUM_OUT_OF_RANGE, PackLocale::Es) => {
            c"El umbral de quórum de un elemento está fuera de 50-100 %. Ponlo entre 50 y 100 y vuelve a hornear."
        }
        (CODE_ALL_TRANSPARENT, PackLocale::En) => {
            c"An element has only transparent members, so it can never be recognized. Capture it again with visible content."
        }
        (CODE_ALL_TRANSPARENT, PackLocale::Es) => {
            c"Un elemento tiene todos sus miembros transparentes y nunca se podrá reconocer. Vuelve a capturarlo con contenido visible."
        }
        (CODE_INDISTINGUISHABLE, PackLocale::En) => {
            c"Two elements are indistinguishable: they have the same content, positions and flips. Remove one or make them differ."
        }
        (CODE_INDISTINGUISHABLE, PackLocale::Es) => {
            c"Dos elementos son indistinguibles: tienen el mismo contenido, posiciones y volteos. Elimina uno o haz que se diferencien."
        }
        (CODE_LEGACY_SET, PackLocale::En) => {
            c"The pack contains an element of the previous model, such as a sprite set without positions. Convert it into a Pose from its source take."
        }
        (CODE_LEGACY_SET, PackLocale::Es) => {
            c"El pack contiene un elemento del modelo anterior, como un conjunto de sprites sin posiciones. Conviértelo en una Pose desde su toma de origen."
        }
        (CODE_LIMIT_MEMBERS, PackLocale::En) => {
            c"An element has more than 512 members. Split it into smaller elements."
        }
        (CODE_LIMIT_MEMBERS, PackLocale::Es) => {
            c"Un elemento tiene más de 512 miembros. Divídelo en elementos más pequeños."
        }
        (CODE_LIMIT_ELEMENTS, PackLocale::En) => {
            c"The pack has more than 8192 recognition elements. Remove some or split the pack."
        }
        (CODE_LIMIT_ELEMENTS, PackLocale::Es) => {
            c"El pack tiene más de 8192 elementos de reconocimiento. Elimina algunos o divide el pack."
        }
        _ => return None,
    })
}

/// The user-facing text of an identity contract 2 code in `locale`.
pub fn localized_identity_message(code: &str, locale: PackLocale) -> Option<&'static str> {
    localized_identity_message_c(code, locale).and_then(|m| m.to_str().ok())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn codes(findings: &[IdentityFinding]) -> Vec<&'static str> {
        findings.iter().map(|f| f.code).collect()
    }

    /// A distinct opaque content per `seed` (never the transparent one).
    fn content(seed: u64) -> u64 {
        let mut pattern = [0u8; 32];
        pattern[..8].copy_from_slice(&seed.to_le_bytes());
        pattern[8] = 0x11;
        plane_cell_content_hash_v2(&pattern)
    }

    fn set_text(id: u64, plane: u8, tiles: &str, extra: &str) -> String {
        format!(
            "[[set]]\nid = \"0x{id:016x}\"\nplane = {plane}\nasset = \"a.png\"\n\
             tiles = \"{tiles}\"\n{extra}"
        )
    }

    /// `tiles` from (content, cx, cy, palette, flips).
    fn tiles(members: &[(u64, i16, i16, u8, u8)]) -> String {
        members
            .iter()
            .map(|(c, x, y, p, f)| format!("0x{c:016x}:{x},{y}:{p}:{f}"))
            .collect::<Vec<_>>()
            .join("|")
    }

    fn pose_text(id: u64, members: &str, extra: &str) -> String {
        format!(
            "[[pose]]\nid = \"0x{id:016x}\"\nasset = \"p.png\"\nmembers = \"{members}\"\n{extra}"
        )
    }

    fn drawings(text: &str) -> Vec<&'static str> {
        codes(&validate_identity_v2(Some(text), None))
    }

    fn poses(text: &str) -> Vec<&'static str> {
        codes(&validate_identity_v2(None, Some(text)))
    }

    // -- IR-6.02 ------------------------------------------------------------

    #[test]
    fn ir602_quorum_pct_range() {
        let t = tiles(&[(content(1), 0, 0, 0, 0)]);
        for (pct, bad) in [
            (49, true),
            (50, false),
            (90, false),
            (100, false),
            (101, true),
        ] {
            let c = drawings(&set_text(
                1,
                0,
                &t,
                &format!("quorum = true\nquorum_pct = {pct}\n"),
            ));
            assert_eq!(
                c.contains(&CODE_QUORUM_OUT_OF_RANGE),
                bad,
                "Drawing quorum_pct = {pct}: {c:?}"
            );
            let c = poses(&pose_text(
                1,
                "0xAA:1,1:0,0:0",
                &format!("quorum_pct = {pct}\n"),
            ));
            assert_eq!(
                c.contains(&CODE_QUORUM_OUT_OF_RANGE),
                bad,
                "Pose quorum_pct = {pct}: {c:?}"
            );
        }
        let c = drawings(&set_text(1, 0, &t, "quorum_pct = \"90\"\n"));
        assert!(
            c.contains(&CODE_QUORUM_OUT_OF_RANGE),
            "a non-integer threshold: {c:?}"
        );
        assert!(
            drawings(&set_text(1, 0, &t, "")).is_empty(),
            "no threshold is the default 90"
        );
    }

    // -- IR-6.03 ------------------------------------------------------------

    #[test]
    fn ir603_all_transparent_f12() {
        let empty = transparent_cell_content_v2();
        let all = tiles(&[(empty, 0, 0, 2, 0), (empty, 1, 0, 2, 0)]);
        assert_eq!(
            drawings(&set_text(1, 0, &all, "")),
            vec![CODE_ALL_TRANSPARENT]
        );
        let some = tiles(&[(empty, 0, 0, 2, 0), (content(1), 1, 0, 2, 0)]);
        assert!(drawings(&set_text(1, 0, &some, "")).is_empty());
        assert_eq!(
            poses(&pose_text(1, "0xAA:1,1:0,0:4|0xBB:1,1:8,0:4", "")),
            vec![CODE_ALL_TRANSPARENT]
        );
        assert!(poses(&pose_text(1, "0xAA:1,1:0,0:4|0xBB:1,1:8,0:0", "")).is_empty());
    }

    // -- IR-6.04 (F-4) ------------------------------------------------------

    /// F-4: a two-cell Drawing of contents `a` and `b` in palette `pal`.
    fn f4(id: u64, plane: u8, a: u64, b: u64, pal: u8, extra: &str) -> String {
        set_text(
            id,
            plane,
            &tiles(&[(a, 0, 0, pal, 0), (b, 1, 0, pal, 1)]),
            extra,
        )
    }

    #[test]
    fn ir604_f4_drawing_pairs() {
        let (a, b, c) = (content(1), content(2), content(3));
        let pair = |x: String, y: String| drawings(&(x + &y));
        // Different content: distinguishable.
        assert!(pair(f4(1, 0, a, b, 2, ""), f4(2, 0, a, c, 2, "")).is_empty());
        // Same members, positions and flips: indistinguishable.
        assert_eq!(
            pair(f4(1, 0, a, b, 2, ""), f4(2, 0, a, b, 2, "")),
            vec![CODE_INDISTINGUISHABLE]
        );
        // The same arrangement shifted: still indistinguishable (relative positions).
        let shifted = set_text(2, 0, &tiles(&[(a, 5, 3, 2, 0), (b, 6, 3, 2, 1)]), "");
        assert_eq!(
            pair(f4(1, 0, a, b, 2, ""), shifted),
            vec![CODE_INDISTINGUISHABLE]
        );
        // Only the palette differs: distinguishable.
        assert!(pair(f4(1, 0, a, b, 2, ""), f4(2, 0, a, b, 3, "")).is_empty());
        // Only the palette differs and one is palette free: indistinguishable.
        assert_eq!(
            pair(
                f4(1, 0, a, b, 2, ""),
                f4(2, 0, a, b, 3, "palette_free = true\n")
            ),
            vec![CODE_INDISTINGUISHABLE]
        );
        assert_eq!(
            pair(
                f4(1, 0, a, b, 2, "palette_free = true\n"),
                f4(2, 0, a, b, 3, "")
            ),
            vec![CODE_INDISTINGUISHABLE]
        );
        // Another plane: distinguishable.
        assert!(pair(f4(1, 0, a, b, 2, ""), f4(2, 1, a, b, 2, "")).is_empty());
        // A different flip: distinguishable.
        let flipped = set_text(2, 0, &tiles(&[(a, 0, 0, 2, 0), (b, 1, 0, 2, 0)]), "");
        assert!(pair(f4(1, 0, a, b, 2, ""), flipped).is_empty());
        // A transparent member does not distinguish (only significant members count).
        let empty = transparent_cell_content_v2();
        let padded = set_text(
            2,
            0,
            &tiles(&[(a, 0, 0, 2, 0), (b, 1, 0, 2, 1), (empty, 2, 0, 2, 0)]),
            "",
        );
        assert_eq!(
            pair(f4(1, 0, a, b, 2, ""), padded),
            vec![CODE_INDISTINGUISHABLE]
        );
    }

    #[test]
    fn ir604_mirror_counts_only_when_allowed() {
        let (a, b) = (content(1), content(2));
        // `mirrored` is the horizontal mirror of f4(…, a, b, 2): b at x 0
        // with its H flip toggled, a at x 1 with H flip.
        let mirrored =
            |extra: &str| set_text(2, 0, &tiles(&[(b, 0, 0, 2, 0), (a, 1, 0, 2, 1)]), extra);
        assert!(drawings(&(f4(1, 0, a, b, 2, "") + &mirrored(""))).is_empty());
        assert_eq!(
            drawings(&(f4(1, 0, a, b, 2, "") + &mirrored("mirror = true\n"))),
            vec![CODE_INDISTINGUISHABLE]
        );
        assert_eq!(
            drawings(&(f4(1, 0, a, b, 2, "mirror = true\n") + &mirrored(""))),
            vec![CODE_INDISTINGUISHABLE]
        );
    }

    #[test]
    fn ir604_poses_compare_in_four_orientations() {
        // B is A mirrored horizontally: 16x8 + 8x8 sprites.
        let a = "0xAA:2,1:0,0:0|0xBB:1,1:16,0:0";
        let b = "0xBB:1,1:0,0:1|0xAA:2,1:8,0:1";
        assert_eq!(
            poses(&(pose_text(1, a, "") + &pose_text(2, b, ""))),
            vec![CODE_INDISTINGUISHABLE]
        );
        // Vertical mirror too.
        let v = "0xAA:2,1:0,0:2|0xBB:1,1:16,0:2";
        assert_eq!(
            poses(&(pose_text(1, a, "") + &pose_text(2, v, ""))),
            vec![CODE_INDISTINGUISHABLE]
        );
        // Another relative position: distinguishable.
        let other = "0xAA:2,1:0,0:0|0xBB:1,1:24,0:0";
        assert!(poses(&(pose_text(1, a, "") + &pose_text(2, other, ""))).is_empty());
    }

    // -- IR-6.05 (F-11) -----------------------------------------------------

    /// F-11: 8192 two-by-two Drawings with distinct contents, as text.
    fn f11_text(elements: usize, members_each: usize) -> String {
        let mut text = String::new();
        for i in 0..elements {
            let members: Vec<(u64, i16, i16, u8, u8)> = (0..members_each)
                .map(|k| {
                    (
                        content((i * members_each + k) as u64),
                        (k % 2) as i16,
                        (k / 2) as i16,
                        2,
                        0,
                    )
                })
                .collect();
            text += &set_text(i as u64 + 1, (i % 2) as u8, &tiles(&members), "");
        }
        text
    }

    #[test]
    fn ir605_f11_validates_8192_elements_fast() {
        for members_each in [4usize, 64] {
            let text = f11_text(MAX_ELEMENTS_PER_PACK, members_each);
            let start = std::time::Instant::now();
            let findings = validate_identity_v2(Some(&text), None);
            let elapsed = start.elapsed();
            println!(
                "F-11: {} elements x {members_each} members validated in {:.1} ms",
                MAX_ELEMENTS_PER_PACK,
                elapsed.as_secs_f64() * 1000.0
            );
            assert!(
                findings.is_empty(),
                "F-11 is a valid pack: {:?}",
                &findings[..findings.len().min(3)]
            );
            // RNF-2: under one second in the Release build; a debug build only
            // reports its time.
            if !cfg!(debug_assertions) {
                assert!(
                    elapsed.as_secs_f64() < 1.0,
                    "8192 elements took {elapsed:?}"
                );
            }
        }
    }

    #[test]
    fn ir605_many_identical_elements_stay_linear() {
        // 8192 copies of one Drawing: every copy after the first is reported,
        // each against an earlier one, without comparing every pair.
        let t = tiles(&[(content(7), 0, 0, 1, 0)]);
        let text: String = (0..MAX_ELEMENTS_PER_PACK)
            .map(|i| set_text(i as u64 + 1, 0, &t, ""))
            .collect();
        let findings = validate_identity_v2(Some(&text), None);
        assert_eq!(findings.len(), MAX_ELEMENTS_PER_PACK - 1);
        assert!(findings.iter().all(|f| f.code == CODE_INDISTINGUISHABLE));
    }

    // -- IR-6.06 ------------------------------------------------------------

    #[test]
    fn ir606_member_limit() {
        for (n, bad) in [(512usize, false), (513, true)] {
            let members: Vec<(u64, i16, i16, u8, u8)> = (0..n)
                .map(|k| (content(k as u64), (k % 32) as i16, (k / 32) as i16, 0, 0))
                .collect();
            let c = drawings(&set_text(1, 0, &tiles(&members), ""));
            assert_eq!(
                c.contains(&CODE_LIMIT_MEMBERS),
                bad,
                "{n} Drawing members: {c:?}"
            );
            let pose: Vec<String> = (0..n)
                .map(|k| format!("0x{:x}:1,1:{},{}:0", k + 1, (k % 32) * 8, (k / 32) * 8))
                .collect();
            let c = poses(&pose_text(1, &pose.join("|"), ""));
            assert_eq!(
                c.contains(&CODE_LIMIT_MEMBERS),
                bad,
                "{n} Pose members: {c:?}"
            );
        }
    }

    #[test]
    fn ir606_element_limit() {
        for (n, bad) in [(8192usize, false), (8193, true)] {
            let c = codes(&validate_identity_v2(Some(&f11_text(n, 1)), None));
            assert_eq!(c.contains(&CODE_LIMIT_ELEMENTS), bad, "{n} elements");
            assert_eq!(
                c.iter().filter(|c| **c == CODE_LIMIT_ELEMENTS).count(),
                usize::from(bad)
            );
        }
        // Drawings and Poses count together.
        let pose = pose_text(1, "0xAA:1,1:0,0:0", "");
        let c = codes(&validate_identity_v2(Some(&f11_text(8192, 1)), Some(&pose)));
        assert!(c.contains(&CODE_LIMIT_ELEMENTS));
    }

    // -- IR-6.07 ------------------------------------------------------------

    #[test]
    fn ir607_legacy_sets_in_v2() {
        // A sprite set without relative positions (the pre-Pose model).
        assert_eq!(
            poses("[[pose]]\nhashes = [\"0xAA\", \"0xBB\"]\nasset = \"p.png\"\n"),
            vec![CODE_LEGACY_SET]
        );
        // v1 Poses with positions are not v2 elements either.
        assert_eq!(
            poses("[[pose]]\nhashes = [\"0xAA\"]\nrel = \"0,0\"\nasset = \"p.png\"\n"),
            vec![CODE_LEGACY_SET]
        );
        // A Drawing whose tiles are the v1 format.
        assert_eq!(
            drawings(&set_text(1, 0, "0x1111:0,0|0x2222:1,0", "")),
            vec![CODE_LEGACY_SET]
        );
    }

    // -- IR-6.09 ------------------------------------------------------------

    #[test]
    fn ir609_six_codes_in_two_languages() {
        for code in IDENTITY_V2_CODES {
            let en = localized_identity_message(code, PackLocale::En).unwrap_or("");
            let es = localized_identity_message(code, PackLocale::Es).unwrap_or("");
            assert!(!en.is_empty(), "missing EN message for {code}");
            assert!(!es.is_empty(), "missing ES message for {code}");
            assert_ne!(en, es, "EN and ES must differ for {code}");
        }
        assert!(localized_identity_message("pack.nombre", PackLocale::En).is_none());
    }
}
