//! Pose matcher v2 (spec 014, M-4, PT-4).
//!
//! Pure Rust implementation of v2 Pose matching:
//! - Catalog of v2 poses with precomputed significant member indices
//! - Frame appearances from v2 observation (`drawn_rows` + optional `SPRITE_OUTCOME`)
//! - Multi-index anchoring when a pose repeats the anchor hash (RF-6.1, E-7)
//! - All 4 orientations with per-member flip verification (RF-13.2, R-9)
//! - Palette invariance (RF-12.6, R-8)
//! - Excuses for off-screen, transparent, and fully dropped/masked sprites (E-8)
//! - Partial line-drop comparison and undrawn-line reporting for HD clipping (R-10, RF-8.3)
//! - Common quorum arithmetic and disjoint instance resolution (RF-4, RF-5.1, RF-6.2, R-12)
//! - Non-early-exit diagnostic mode with RF-1.2 states

use crate::identity_v2::quorum_required;
use std::collections::{HashMap, HashSet};

/// Orientation of a Pose instance on screen (R-9).
#[derive(Copy, Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum OrientationV2 {
    /// No flip.
    Normal = 0,
    /// Horizontal flip.
    FlipH = 1,
    /// Vertical flip.
    FlipV = 2,
    /// Horizontal and vertical flip.
    FlipHV = 3,
}

impl OrientationV2 {
    /// All four orientations in canonical order.
    pub const ALL: [OrientationV2; 4] = [
        OrientationV2::Normal,
        OrientationV2::FlipH,
        OrientationV2::FlipV,
        OrientationV2::FlipHV,
    ];

    /// Whether horizontal flip is active for this orientation.
    #[must_use]
    pub const fn h_flip(self) -> bool {
        matches!(self, OrientationV2::FlipH | OrientationV2::FlipHV)
    }

    /// Whether vertical flip is active for this orientation.
    #[must_use]
    pub const fn v_flip(self) -> bool {
        matches!(self, OrientationV2::FlipV | OrientationV2::FlipHV)
    }
}

/// One member sprite in a v2 Pose definition (IR-4.01).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PoseMemberV2 {
    /// Flip-invariant v2 sprite pattern hash.
    pub hash: u64,
    /// Width in 8x8 tiles (1..=4).
    pub w_tiles: u8,
    /// Height in 8x8 tiles (1..=4).
    pub h_tiles: u8,
    /// Horizontal flip captured in the Pose.
    pub h_flip: bool,
    /// Vertical flip captured in the Pose.
    pub v_flip: bool,
    /// Relative X offset in pixels from the Pose origin.
    pub dx: i16,
    /// Relative Y offset in pixels from the Pose origin.
    pub dy: i16,
    /// True if all nibbles of the sprite's tiles are 0.
    pub transparent: bool,
}

/// Matching options for a v2 Pose (IR-4.01).
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub struct PoseOptionsV2 {
    /// Whether quorum partial matching is enabled.
    pub quorum_enabled: bool,
    /// Quorum threshold percentage (1..=100).
    pub quorum_percent: u8,
    /// Priority rank (Pose = 3, Keyframe = 4).
    pub rank: u8,
}

impl Default for PoseOptionsV2 {
    fn default() -> Self {
        Self {
            quorum_enabled: false,
            quorum_percent: 100,
            rank: 3,
        }
    }
}

/// A v2 Pose entry in the in-memory catalog (IR-4.01).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PoseEntryV2 {
    /// Unique element identifier.
    pub id: u64,
    /// Human-readable element name.
    pub name: String,
    /// Bounding box width in pixels.
    pub width_px: u16,
    /// Bounding box height in pixels.
    pub height_px: u16,
    /// Matching and ranking options.
    pub options: PoseOptionsV2,
    /// Ordered list of member sprites.
    pub members: Vec<PoseMemberV2>,
    /// Precomputed indices of non-transparent members.
    pub significant_indices: Vec<usize>,
    /// Precomputed count of non-transparent members.
    pub significant_count: usize,
}

impl PoseEntryV2 {
    /// Construct a `PoseEntryV2` with precomputed significant member indices.
    #[must_use]
    pub fn new(
        id: u64,
        name: String,
        width_px: u16,
        height_px: u16,
        options: PoseOptionsV2,
        members: Vec<PoseMemberV2>,
    ) -> Self {
        let significant_indices: Vec<usize> = members
            .iter()
            .enumerate()
            .filter_map(|(idx, m)| (!m.transparent).then_some(idx))
            .collect();
        let significant_count = significant_indices.len();
        Self {
            id,
            name,
            width_px,
            height_px,
            options,
            members,
            significant_indices,
            significant_count,
        }
    }

    /// Bounding box area in pixels.
    #[must_use]
    pub const fn area_px(&self) -> u32 {
        self.width_px as u32 * self.height_px as u32
    }
}

/// In-memory catalog of v2 Poses (IR-4.01).
#[derive(Default, Clone, Debug)]
pub struct PoseCatalogV2 {
    entries: Vec<PoseEntryV2>,
}

impl PoseCatalogV2 {
    /// Create an empty catalog.
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    /// Add a Pose entry to the catalog.
    pub fn add(&mut self, entry: PoseEntryV2) {
        self.entries.push(entry);
    }

    /// All Pose entries in the catalog.
    #[must_use]
    pub fn entries(&self) -> &[PoseEntryV2] {
        &self.entries
    }
}

/// One observed sprite appearance in a frame (IR-4.02).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpriteAppearanceV2 {
    /// SAT slot index (0..79).
    pub slot: u8,
    /// Flip-invariant v2 sprite pattern hash.
    pub hash: u64,
    /// Width in 8x8 tiles (1..=4).
    pub w_tiles: u8,
    /// Height in 8x8 tiles (1..=4).
    pub h_tiles: u8,
    /// Observed horizontal flip.
    pub h_flip: bool,
    /// Observed vertical flip.
    pub v_flip: bool,
    /// Screen X coordinate in pixels.
    pub screen_x: i16,
    /// Screen Y coordinate in pixels.
    pub screen_y: i16,
    /// Palette index (0..=3), ignored during Pose matching (RF-12.6, R-8).
    pub palette: u8,
    /// True if all tile bytes are zero.
    pub transparent: bool,
    /// True if `drawn_rows` reports at least one drawn scanline.
    pub drawn: bool,
    /// First drawn scanline `[drawn_y0, drawn_y1)` in screen coordinates.
    pub drawn_y0: i16,
    /// Exclusive end drawn scanline in screen coordinates.
    pub drawn_y1: i16,
    /// True if the sprite is drawn on some lines and dropped on others (R-10).
    pub partial_line_drop: bool,
    /// True if Tessera `SPRITE_OUTCOME` is available for this frame.
    pub sprite_outcome_available: bool,
    /// True if `!DRAWN && (DROP_LINE | DROP_PIXEL | MASKED_X0)` when outcome is available.
    pub excused_by_outcome: bool,
}

/// Active screen geometry and capability flags for Pose matching.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub struct PoseFrameConfigV2 {
    /// Active screen width in pixels (256 or 320).
    pub active_width: i16,
    /// Active screen height in pixels (224 or 240).
    pub active_height: i16,
    /// Whether `SPRITE_OUTCOME` is available in this session/frame.
    pub sprite_outcome_available: bool,
}

impl Default for PoseFrameConfigV2 {
    fn default() -> Self {
        Self {
            active_width: 320,
            active_height: 224,
            sprite_outcome_available: false,
        }
    }
}

/// Classification of a Pose match (R-4, R-5, RF-5.1).
#[derive(Copy, Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum PoseMatchKindV2 {
    /// Not recognized.
    None = 0,
    /// Partial quorum match.
    Partial = 1,
    /// Complete exact match.
    Complete = 2,
}

/// Per-member clipping details returned in a recognized Pose (IR-4.11).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PoseMemberMatchV2 {
    /// Index of the member in `PoseEntryV2::members`.
    pub member_index: usize,
    /// Index of the matched `SpriteAppearanceV2` (if matched).
    pub appearance_index: Option<usize>,
    /// Local scanline offsets `[0, h_px)` that were NOT drawn by the VDP (RF-8.3, DT-2).
    pub undrawn_lines: Vec<u16>,
}

/// One resolved Pose instance in a frame (IR-4.08, IR-4.11).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PoseMatchResultV2 {
    /// Match classification (`Complete` or `Partial`).
    pub kind: PoseMatchKindV2,
    /// Pose element ID.
    pub element_id: u64,
    /// Priority rank.
    pub rank: u8,
    /// Detected orientation on screen.
    pub orientation: OrientationV2,
    /// Origin X in screen pixels.
    pub origin_x: i16,
    /// Origin Y in screen pixels.
    pub origin_y: i16,
    /// Number of matched significant members.
    pub matched_count: usize,
    /// Number of visible significant members.
    pub visible_count: usize,
    /// Bounding box area in pixels.
    pub area_px: u32,
    /// Indices of consumed `SpriteAppearanceV2` items.
    pub claimed_appearances: Vec<usize>,
    /// Per-member match and undrawn-line clipping info.
    pub member_matches: Vec<PoseMemberMatchV2>,
}

/// Reason a Pose member was not visible in diagnostic mode (IR-4.10).
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub enum PoseNotVisibleReasonV2 {
    /// Outside the active screen area (R-2).
    OffScreen,
    /// Dropped or masked on all lines with `SPRITE_OUTCOME` available (E-8).
    DroppedByOutcome,
    /// Dropped/absent without `SPRITE_OUTCOME` (E-9).
    DroppedToleranceUnavailable,
}

impl PoseNotVisibleReasonV2 {
    /// Human-readable diagnostic label (IR-4.10).
    #[must_use]
    pub const fn label(self) -> &'static str {
        match self {
            Self::OffScreen => "not visible: off-screen",
            Self::DroppedByOutcome => "not visible: dropped by VDP",
            Self::DroppedToleranceUnavailable => "no visible: descartado; tolerancia no disponible",
        }
    }
}

/// RF-1.2 diagnostic status for a single Pose member (IR-4.10).
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub enum PoseMemberDiagStatusV2 {
    /// Member matched.
    Matched,
    /// Sprite at expected position had different content.
    DifferentContent,
    /// Sprite was already claimed by another element.
    Occupied {
        /// Winning element ID.
        owner_id: u64,
        /// Winning element rank.
        owner_rank: u8,
    },
    /// Member was not visible (with reason).
    NotVisible(PoseNotVisibleReasonV2),
    /// Sprite at expected position had wrong flip for this orientation.
    DifferentFlip,
    /// Transparent member with no opaque screen content.
    ExcusedTransparent,
    /// Transparent member where screen has non-transparent content.
    TransparentWithScreenContent,
}

/// Diagnostic report for a single Pose member.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PoseMemberDiagV2 {
    /// Member index in `PoseEntryV2::members`.
    pub member_index: usize,
    /// Expected screen X.
    pub expected_x: i16,
    /// Expected screen Y.
    pub expected_y: i16,
    /// Diagnostic status.
    pub status: PoseMemberDiagStatusV2,
}

/// Full diagnostic report for a Pose placement without early exit (IR-4.10).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PoseDiagReportV2 {
    /// Element ID.
    pub element_id: u64,
    /// Orientation evaluated.
    pub orientation: OrientationV2,
    /// Origin X in screen pixels.
    pub origin_x: i16,
    /// Origin Y in screen pixels.
    pub origin_y: i16,
    /// Matched significant member count.
    pub matched_count: usize,
    /// Visible significant member count.
    pub visible_count: usize,
    /// Per-member statuses.
    pub members: Vec<PoseMemberDiagV2>,
}

/// Owner metadata for occupied appearances in diagnostic mode.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub struct PoseOccupiedOwner {
    /// Winning element ID.
    pub element_id: u64,
    /// Winning element rank.
    pub rank: u8,
}

/// Candidate placement of a Pose on screen.
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub struct PosePlacementV2 {
    /// Orientation of the Pose.
    pub orientation: OrientationV2,
    /// Origin X in screen pixels.
    pub origin_x: i16,
    /// Origin Y in screen pixels.
    pub origin_y: i16,
}

#[inline]
fn member_placed_rect(
    pose: &PoseEntryV2,
    member: &PoseMemberV2,
    ori: OrientationV2,
) -> (i16, i16, bool, bool) {
    let w_px = member.w_tiles as i16 * 8;
    let h_px = member.h_tiles as i16 * 8;
    let dx = if ori.h_flip() {
        pose.width_px as i16 - member.dx - w_px
    } else {
        member.dx
    };
    let dy = if ori.v_flip() {
        pose.height_px as i16 - member.dy - h_px
    } else {
        member.dy
    };
    let exp_h = member.h_flip ^ ori.h_flip();
    let exp_v = member.v_flip ^ ori.v_flip();
    (dx, dy, exp_h, exp_v)
}

#[inline]
fn rect_in_active_area(x: i16, y: i16, w_px: i16, h_px: i16, cfg: PoseFrameConfigV2) -> bool {
    x < cfg.active_width && (x + w_px) > 0 && y < cfg.active_height && (y + h_px) > 0
}

#[inline]
fn compute_undrawn_lines(app: &SpriteAppearanceV2) -> Vec<u16> {
    let h_px = app.h_tiles as i16 * 8;
    let mut lines = Vec::new();
    for ly in 0..h_px {
        let sy = app.screen_y + ly;
        if sy < app.drawn_y0 || sy >= app.drawn_y1 {
            lines.push(ly as u16);
        }
    }
    lines
}

#[inline]
fn classify_pose(matched: usize, visible: usize, opts: PoseOptionsV2) -> PoseMatchKindV2 {
    if visible == 0 {
        return PoseMatchKindV2::None;
    }
    if matched == visible {
        return PoseMatchKindV2::Complete;
    }
    if opts.quorum_enabled && opts.quorum_percent < 100 {
        let req = quorum_required(visible as u32, opts.quorum_percent as u32) as usize;
        if matched >= req {
            return PoseMatchKindV2::Partial;
        }
    }
    PoseMatchKindV2::None
}

fn evaluate_pose_placement(
    pose: &PoseEntryV2,
    appearances: &[SpriteAppearanceV2],
    pos_index: &HashMap<(i16, i16), Vec<usize>>,
    consumed: &[bool],
    cfg: PoseFrameConfigV2,
    placement: PosePlacementV2,
) -> Option<PoseMatchResultV2> {
    let ori = placement.orientation;
    let origin_x = placement.origin_x;
    let origin_y = placement.origin_y;
    let mut matched_count = 0usize;
    let mut visible_count = 0usize;
    let mut claimed = Vec::new();
    let mut member_matches = Vec::with_capacity(pose.members.len());
    let mut used_in_this = vec![false; appearances.len()];

    for (mi, m) in pose.members.iter().enumerate() {
        let (dx, dy, exp_h, exp_v) = member_placed_rect(pose, m, ori);
        let exp_x = origin_x + dx;
        let exp_y = origin_y + dy;
        let w_px = m.w_tiles as i16 * 8;
        let h_px = m.h_tiles as i16 * 8;

        if m.transparent || !rect_in_active_area(exp_x, exp_y, w_px, h_px, cfg) {
            member_matches.push(PoseMemberMatchV2 {
                member_index: mi,
                appearance_index: None,
                undrawn_lines: Vec::new(),
            });
            continue;
        }

        let candidates = pos_index
            .get(&(exp_x, exp_y))
            .map(Vec::as_slice)
            .unwrap_or(&[]);

        // Check if a sprite at (exp_x, exp_y) was fully dropped and excused by SPRITE_OUTCOME (E-8).
        let excused_drop = candidates.iter().any(|&ai| {
            let a = &appearances[ai];
            a.hash == m.hash
                && a.w_tiles == m.w_tiles
                && a.h_tiles == m.h_tiles
                && !a.drawn
                && cfg.sprite_outcome_available
                && a.excused_by_outcome
        });
        if excused_drop {
            member_matches.push(PoseMemberMatchV2 {
                member_index: mi,
                appearance_index: None,
                undrawn_lines: Vec::new(),
            });
            continue;
        }

        visible_count += 1;

        let found = candidates.iter().copied().find(|&ai| {
            if consumed[ai] || used_in_this[ai] {
                return false;
            }
            let a = &appearances[ai];
            a.drawn
                && !a.transparent
                && a.hash == m.hash
                && a.w_tiles == m.w_tiles
                && a.h_tiles == m.h_tiles
                && a.h_flip == exp_h
                && a.v_flip == exp_v
        });

        if let Some(ai) = found {
            used_in_this[ai] = true;
            claimed.push(ai);
            matched_count += 1;
            member_matches.push(PoseMemberMatchV2 {
                member_index: mi,
                appearance_index: Some(ai),
                undrawn_lines: compute_undrawn_lines(&appearances[ai]),
            });
        } else {
            member_matches.push(PoseMemberMatchV2 {
                member_index: mi,
                appearance_index: None,
                undrawn_lines: Vec::new(),
            });
        }
    }

    let kind = classify_pose(matched_count, visible_count, pose.options);
    if kind == PoseMatchKindV2::None {
        return None;
    }

    Some(PoseMatchResultV2 {
        kind,
        element_id: pose.id,
        rank: pose.options.rank,
        orientation: ori,
        origin_x,
        origin_y,
        matched_count,
        visible_count,
        area_px: pose.area_px(),
        claimed_appearances: claimed,
        member_matches,
    })
}

fn better_pose_result(a: &PoseMatchResultV2, b: &PoseMatchResultV2) -> std::cmp::Ordering {
    // RF-5.1 order: Complete > Partial, more matched, more area, lower id.
    b.kind
        .cmp(&a.kind)
        .then_with(|| b.matched_count.cmp(&a.matched_count))
        .then_with(|| b.area_px.cmp(&a.area_px))
        .then_with(|| a.element_id.cmp(&b.element_id))
        .then_with(|| a.origin_y.cmp(&b.origin_y))
        .then_with(|| a.origin_x.cmp(&b.origin_x))
        .then_with(|| a.orientation.cmp(&b.orientation))
}

/// Match a single Pose against unconsumed appearances, anchoring on all member
/// indices that share the anchor hash(es) across all 4 orientations (IR-4.03..IR-4.07).
#[must_use]
pub fn match_pose_candidates_v2(
    pose: &PoseEntryV2,
    appearances: &[SpriteAppearanceV2],
    consumed: &[bool],
    cfg: PoseFrameConfigV2,
) -> Vec<PoseMatchResultV2> {
    if consumed.len() != appearances.len() {
        return Vec::new();
    }
    let index = SpriteFrameIndexV2::new(appearances, consumed);
    match_pose_candidates_indexed_v2(pose, appearances, consumed, cfg, &index)
}

/// The sprites of one frame by content hash and by position (spec 014,
/// IR-8.07). Built once per frame and shared by every Pose of the catalog;
/// `by_hash` holds the drawn, non-transparent, unconsumed appearances.
#[derive(Debug, Default)]
pub struct SpriteFrameIndexV2 {
    by_hash: HashMap<u64, Vec<usize>>,
    pos_index: HashMap<(i16, i16), Vec<usize>>,
}

impl SpriteFrameIndexV2 {
    /// Indexes `appearances`; `consumed` has one entry per appearance.
    #[must_use]
    pub fn new(appearances: &[SpriteAppearanceV2], consumed: &[bool]) -> Self {
        let mut index = Self::default();
        for (ai, a) in appearances.iter().enumerate() {
            index
                .pos_index
                .entry((a.screen_x, a.screen_y))
                .or_default()
                .push(ai);
            if a.drawn && !a.transparent && !consumed.get(ai).copied().unwrap_or(true) {
                index.by_hash.entry(a.hash).or_default().push(ai);
            }
        }
        index
    }
}

/// [`match_pose_candidates_v2`] with a frame index built by the caller from
/// the same `appearances` and `consumed`.
#[must_use]
pub fn match_pose_candidates_indexed_v2(
    pose: &PoseEntryV2,
    appearances: &[SpriteAppearanceV2],
    consumed: &[bool],
    cfg: PoseFrameConfigV2,
    index: &SpriteFrameIndexV2,
) -> Vec<PoseMatchResultV2> {
    if pose.significant_count == 0 || consumed.len() != appearances.len() {
        return Vec::new();
    }
    let by_hash = &index.by_hash;
    let pos_index = &index.pos_index;

    // Collect distinct significant hashes that appear in the frame, sorted by frequency ascending.
    let mut hash_freqs: Vec<(u64, usize)> = Vec::new();
    let mut seen_hashes: HashSet<u64> = HashSet::new();
    for &mi in &pose.significant_indices {
        let h = pose.members[mi].hash;
        if seen_hashes.insert(h) {
            let freq = by_hash.get(&h).map_or(0, Vec::len);
            if freq > 0 {
                hash_freqs.push((h, freq));
            }
        }
    }
    if hash_freqs.is_empty() {
        return Vec::new();
    }
    hash_freqs.sort_by_key(|&(_, f)| f);

    let use_quorum = pose.options.quorum_enabled && pose.options.quorum_percent < 100;
    let anchor_hashes: Vec<u64> = if !use_quorum {
        vec![hash_freqs[0].0]
    } else {
        let req = quorum_required(
            pose.significant_count as u32,
            pose.options.quorum_percent as u32,
        ) as usize;
        let k = pose.significant_count.saturating_sub(req) + 1;
        hash_freqs.into_iter().take(k).map(|(h, _)| h).collect()
    };

    let mut tried: HashSet<(OrientationV2, i16, i16)> = HashSet::new();
    let mut results = Vec::new();

    for ah in anchor_hashes {
        let Some(occs) = by_hash.get(&ah) else {
            continue;
        };
        // IR-4.03: anchor on ALL member indices in the Pose sharing `ah`.
        for &mi in &pose.significant_indices {
            if pose.members[mi].hash != ah {
                continue;
            }
            let m = &pose.members[mi];
            for &ai in occs {
                let app = &appearances[ai];
                if app.w_tiles != m.w_tiles || app.h_tiles != m.h_tiles {
                    continue;
                }
                for ori in OrientationV2::ALL {
                    let (dx, dy, exp_h, exp_v) = member_placed_rect(pose, m, ori);
                    if app.h_flip != exp_h || app.v_flip != exp_v {
                        continue;
                    }
                    let origin_x = app.screen_x - dx;
                    let origin_y = app.screen_y - dy;
                    if !tried.insert((ori, origin_x, origin_y)) {
                        continue;
                    }
                    if let Some(res) = evaluate_pose_placement(
                        pose,
                        appearances,
                        pos_index,
                        consumed,
                        cfg,
                        PosePlacementV2 {
                            orientation: ori,
                            origin_x,
                            origin_y,
                        },
                    ) {
                        results.push(res);
                    }
                }
            }
        }
    }

    results
}

/// Resolve disjoint Pose instances across the catalog in RF-5.1 order (IR-4.08).
#[must_use]
pub fn resolve_pose_instances_v2(
    catalog: &PoseCatalogV2,
    appearances: &[SpriteAppearanceV2],
    cfg: PoseFrameConfigV2,
) -> Vec<PoseMatchResultV2> {
    let mut consumed = vec![false; appearances.len()];
    let mut accepted = Vec::new();

    let mut pool: Vec<PoseMatchResultV2> = Vec::new();
    // IR-8.07: one index of the frame's sprites for every Pose.
    let index = SpriteFrameIndexV2::new(appearances, &consumed);
    for entry in catalog.entries() {
        pool.extend(match_pose_candidates_indexed_v2(
            entry,
            appearances,
            &consumed,
            cfg,
            &index,
        ));
    }
    pool.sort_by(better_pose_result);

    let mut pos_index: HashMap<(i16, i16), Vec<usize>> = HashMap::new();
    for (ai, a) in appearances.iter().enumerate() {
        pos_index
            .entry((a.screen_x, a.screen_y))
            .or_default()
            .push(ai);
    }

    let entry_by_id: HashMap<u64, &PoseEntryV2> =
        catalog.entries().iter().map(|e| (e.id, e)).collect();

    let mut idx = 0;
    while idx < pool.len() {
        let cand = pool[idx].clone();
        idx += 1;

        let conflict = cand.claimed_appearances.iter().any(|&ai| consumed[ai]);
        if conflict {
            if let Some(&entry) = entry_by_id.get(&cand.element_id)
                && let Some(re_eval) = evaluate_pose_placement(
                    entry,
                    appearances,
                    &pos_index,
                    &consumed,
                    cfg,
                    PosePlacementV2 {
                        orientation: cand.orientation,
                        origin_x: cand.origin_x,
                        origin_y: cand.origin_y,
                    },
                )
            {
                pool.push(re_eval);
                pool[idx..].sort_by(better_pose_result);
            }
            continue;
        }

        for &ai in &cand.claimed_appearances {
            consumed[ai] = true;
        }
        accepted.push(cand);
    }

    accepted
}

/// Non-early-exit diagnostic evaluation of a Pose placement (IR-4.10, RF-1.2).
#[must_use]
pub fn diagnose_pose_placement_v2(
    pose: &PoseEntryV2,
    appearances: &[SpriteAppearanceV2],
    consumed: &[bool],
    owners: &[PoseOccupiedOwner],
    cfg: PoseFrameConfigV2,
    placement: PosePlacementV2,
) -> PoseDiagReportV2 {
    let ori = placement.orientation;
    let origin_x = placement.origin_x;
    let origin_y = placement.origin_y;
    let mut pos_index: HashMap<(i16, i16), Vec<usize>> = HashMap::new();
    for (ai, a) in appearances.iter().enumerate() {
        pos_index
            .entry((a.screen_x, a.screen_y))
            .or_default()
            .push(ai);
    }

    let mut matched_count = 0usize;
    let mut visible_count = 0usize;
    let mut members = Vec::with_capacity(pose.members.len());

    for (mi, m) in pose.members.iter().enumerate() {
        let (dx, dy, exp_h, exp_v) = member_placed_rect(pose, m, ori);
        let exp_x = origin_x + dx;
        let exp_y = origin_y + dy;
        let w_px = m.w_tiles as i16 * 8;
        let h_px = m.h_tiles as i16 * 8;

        let candidates = pos_index
            .get(&(exp_x, exp_y))
            .map(Vec::as_slice)
            .unwrap_or(&[]);

        if m.transparent {
            let has_screen_content = candidates.iter().any(|&ai| {
                let a = &appearances[ai];
                a.drawn && !a.transparent
            });
            let status = if has_screen_content {
                PoseMemberDiagStatusV2::TransparentWithScreenContent
            } else {
                PoseMemberDiagStatusV2::ExcusedTransparent
            };
            members.push(PoseMemberDiagV2 {
                member_index: mi,
                expected_x: exp_x,
                expected_y: exp_y,
                status,
            });
            continue;
        }

        if !rect_in_active_area(exp_x, exp_y, w_px, h_px, cfg) {
            members.push(PoseMemberDiagV2 {
                member_index: mi,
                expected_x: exp_x,
                expected_y: exp_y,
                status: PoseMemberDiagStatusV2::NotVisible(PoseNotVisibleReasonV2::OffScreen),
            });
            continue;
        }

        let dropped_app = candidates.iter().copied().find(|&ai| {
            let a = &appearances[ai];
            a.hash == m.hash && a.w_tiles == m.w_tiles && a.h_tiles == m.h_tiles && !a.drawn
        });

        if let Some(ai) = dropped_app {
            if cfg.sprite_outcome_available && appearances[ai].excused_by_outcome {
                members.push(PoseMemberDiagV2 {
                    member_index: mi,
                    expected_x: exp_x,
                    expected_y: exp_y,
                    status: PoseMemberDiagStatusV2::NotVisible(
                        PoseNotVisibleReasonV2::DroppedByOutcome,
                    ),
                });
                continue;
            }
            visible_count += 1;
            members.push(PoseMemberDiagV2 {
                member_index: mi,
                expected_x: exp_x,
                expected_y: exp_y,
                status: PoseMemberDiagStatusV2::NotVisible(
                    PoseNotVisibleReasonV2::DroppedToleranceUnavailable,
                ),
            });
            continue;
        }

        visible_count += 1;
        let status = if let Some(&ai) = candidates.iter().find(|&&ai| {
            let a = &appearances[ai];
            a.drawn
                && !a.transparent
                && a.hash == m.hash
                && a.w_tiles == m.w_tiles
                && a.h_tiles == m.h_tiles
                && a.h_flip == exp_h
                && a.v_flip == exp_v
                && !consumed[ai]
        }) {
            let _ = ai;
            matched_count += 1;
            PoseMemberDiagStatusV2::Matched
        } else if let Some(&ai) = candidates.iter().find(|&&ai| {
            let a = &appearances[ai];
            a.drawn
                && !a.transparent
                && a.hash == m.hash
                && a.w_tiles == m.w_tiles
                && a.h_tiles == m.h_tiles
                && a.h_flip == exp_h
                && a.v_flip == exp_v
                && consumed[ai]
        }) {
            let owner = owners.get(ai).copied().unwrap_or(PoseOccupiedOwner {
                element_id: 0,
                rank: 0,
            });
            PoseMemberDiagStatusV2::Occupied {
                owner_id: owner.element_id,
                owner_rank: owner.rank,
            }
        } else if candidates.iter().any(|&ai| {
            let a = &appearances[ai];
            a.drawn
                && !a.transparent
                && a.hash == m.hash
                && (a.h_flip != exp_h || a.v_flip != exp_v)
        }) {
            PoseMemberDiagStatusV2::DifferentFlip
        } else {
            PoseMemberDiagStatusV2::DifferentContent
        };

        members.push(PoseMemberDiagV2 {
            member_index: mi,
            expected_x: exp_x,
            expected_y: exp_y,
            status,
        });
    }

    PoseDiagReportV2 {
        element_id: pose.id,
        orientation: ori,
        origin_x,
        origin_y,
        matched_count,
        visible_count,
        members,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn make_app(
        slot: u8,
        hash: u64,
        x: i16,
        y: i16,
        h_flip: bool,
        v_flip: bool,
    ) -> SpriteAppearanceV2 {
        SpriteAppearanceV2 {
            slot,
            hash,
            w_tiles: 2,
            h_tiles: 2,
            h_flip,
            v_flip,
            screen_x: x,
            screen_y: y,
            palette: 0,
            transparent: false,
            drawn: true,
            drawn_y0: y,
            drawn_y1: y + 16,
            partial_line_drop: false,
            sprite_outcome_available: false,
            excused_by_outcome: false,
        }
    }

    fn make_member(hash: u64, dx: i16, dy: i16, h_flip: bool, v_flip: bool) -> PoseMemberV2 {
        PoseMemberV2 {
            hash,
            w_tiles: 2,
            h_tiles: 2,
            h_flip,
            v_flip,
            dx,
            dy,
            transparent: false,
        }
    }

    #[test]
    fn ir401_ir402_catalog_and_appearances() {
        let mut cat = PoseCatalogV2::new();
        let entry = PoseEntryV2::new(
            1,
            "Hero".into(),
            32,
            32,
            PoseOptionsV2 {
                quorum_enabled: true,
                quorum_percent: 80,
                rank: 3,
            },
            vec![
                make_member(101, 0, 0, false, false),
                PoseMemberV2 {
                    hash: 0,
                    w_tiles: 1,
                    h_tiles: 1,
                    h_flip: false,
                    v_flip: false,
                    dx: 16,
                    dy: 0,
                    transparent: true,
                },
                make_member(102, 0, 16, false, false),
            ],
        );
        cat.add(entry);
        assert_eq!(cat.entries().len(), 1);
        assert_eq!(cat.entries()[0].significant_count, 2);
        assert!(cat.entries()[0].options.quorum_enabled);
    }

    #[test]
    fn ir403_e7_repeated_hash_anchors_on_all_indices() {
        // Pose has members 0 and 3 with the same hash (777).
        // Member 0 is off-screen at x=-20; member 3 is on-screen!
        let pose = PoseEntryV2::new(
            10,
            "E7".into(),
            64,
            16,
            PoseOptionsV2::default(),
            vec![
                make_member(777, 0, 0, false, false),
                make_member(778, 16, 0, false, false),
                make_member(779, 32, 0, false, false),
                make_member(777, 48, 0, false, false),
            ],
        );
        let cfg = PoseFrameConfigV2::default();
        // Origin at (-20, 40): member 0 at -20 (off-screen), 1 at -4 (partial), 2 at 12, 3 at 28
        let apps = vec![
            make_app(1, 778, -4, 40, false, false),
            make_app(2, 779, 12, 40, false, false),
            make_app(3, 777, 28, 40, false, false),
        ];
        let consumed = vec![false; apps.len()];
        let res = match_pose_candidates_v2(&pose, &apps, &consumed, cfg);
        assert_eq!(res.len(), 1);
        assert_eq!(res[0].kind, PoseMatchKindV2::Complete);
        assert_eq!(res[0].matched_count, 3);
        assert_eq!(res[0].visible_count, 3);
    }

    #[test]
    fn ir404_ir409_four_orientations_and_palette_invariance() {
        let pose = PoseEntryV2::new(
            20,
            "Walk".into(),
            32,
            16,
            PoseOptionsV2::default(),
            vec![
                make_member(11, 0, 0, false, false),
                make_member(22, 16, 0, true, false),
            ],
        );
        let cfg = PoseFrameConfigV2::default();

        // FlipH orientation: member 0 at dx=16 (h_flip=true), member 1 at dx=0 (h_flip=false)
        // Also use palette 3 instead of 0 (IR-4.09).
        let mut a0 = make_app(0, 11, 116, 50, true, false);
        let mut a1 = make_app(1, 22, 100, 50, false, false);
        a0.palette = 3;
        a1.palette = 2;
        let apps = vec![a0, a1];
        let res = match_pose_candidates_v2(&pose, &apps, &[false, false], cfg);
        assert_eq!(res.len(), 1);
        assert_eq!(res[0].orientation, OrientationV2::FlipH);

        // Wrong flip for FlipH should not match
        let wrong_flip = vec![
            make_app(0, 11, 116, 50, false, false),
            make_app(1, 22, 100, 50, false, false),
        ];
        let res_bad = match_pose_candidates_v2(&pose, &wrong_flip, &[false, false], cfg);
        assert!(res_bad.is_empty());
    }

    #[test]
    fn ir405_ir406_ir411_e8_full_and_partial_line_drop() {
        let pose = PoseEntryV2::new(
            30,
            "E8".into(),
            80,
            16,
            PoseOptionsV2::default(),
            vec![
                make_member(1, 0, 0, false, false),
                make_member(2, 16, 0, false, false),
                make_member(3, 32, 0, false, false),
                make_member(4, 48, 0, false, false),
                make_member(5, 64, 0, false, false),
            ],
        );

        // Part 1: sprite 4 fully dropped and excused by SPRITE_OUTCOME -> Pose recognized!
        let mut apps_full_drop = vec![
            make_app(0, 1, 20, 40, false, false),
            make_app(1, 2, 36, 40, false, false),
            make_app(2, 3, 52, 40, false, false),
            make_app(3, 4, 68, 40, false, false),
            make_app(4, 5, 84, 40, false, false),
        ];
        apps_full_drop[4].drawn = false;
        apps_full_drop[4].drawn_y1 = 40;
        apps_full_drop[4].sprite_outcome_available = true;
        apps_full_drop[4].excused_by_outcome = true;

        let cfg_tessera = PoseFrameConfigV2 {
            active_width: 320,
            active_height: 224,
            sprite_outcome_available: true,
        };
        let res1 = match_pose_candidates_v2(&pose, &apps_full_drop, &[false; 5], cfg_tessera);
        assert_eq!(res1.len(), 1);
        assert_eq!(res1[0].matched_count, 4);
        assert_eq!(res1[0].visible_count, 4);

        // Without Tessera (E-9), dropped sprite is NOT excused -> fails!
        let cfg_libretro = PoseFrameConfigV2 {
            active_width: 320,
            active_height: 224,
            sprite_outcome_available: false,
        };
        let res_e9 = match_pose_candidates_v2(&pose, &apps_full_drop, &[false; 5], cfg_libretro);
        assert!(res_e9.is_empty());

        // Part 2: sprite 4 drawn on lines 0..9 and dropped on 10..15 -> compared normally & undrawn_lines=[10..=15]
        let mut apps_partial = apps_full_drop.clone();
        apps_partial[4].drawn = true;
        apps_partial[4].drawn_y0 = 40;
        apps_partial[4].drawn_y1 = 50; // [40, 50) = lines 0..9
        apps_partial[4].partial_line_drop = true;
        apps_partial[4].excused_by_outcome = false;

        let res2 = match_pose_candidates_v2(&pose, &apps_partial, &[false; 5], cfg_tessera);
        assert_eq!(res2.len(), 1);
        assert_eq!(res2[0].matched_count, 5);
        assert_eq!(
            res2[0].member_matches[4].undrawn_lines,
            vec![10, 11, 12, 13, 14, 15]
        );
    }

    #[test]
    fn ir407_ir408_quorum_and_disjoint_instances_f5() {
        let mut cat = PoseCatalogV2::new();
        cat.add(PoseEntryV2::new(
            1,
            "F5".into(),
            32,
            16,
            PoseOptionsV2 {
                quorum_enabled: true,
                quorum_percent: 50,
                rank: 3,
            },
            vec![
                make_member(501, 0, 0, false, false),
                make_member(502, 16, 0, false, false),
            ],
        ));
        let cfg = PoseFrameConfigV2::default();

        // F-5: 2 disjoint instances
        let disjoint_apps = vec![
            make_app(0, 501, 20, 20, false, false),
            make_app(1, 502, 36, 20, false, false),
            make_app(2, 501, 120, 20, false, false),
            make_app(3, 502, 136, 20, false, false),
        ];
        let res_f5 = resolve_pose_instances_v2(&cat, &disjoint_apps, cfg);
        assert_eq!(res_f5.len(), 2);

        // Overlapping case: 3 sprites where middle sprite (slot 1) could belong to 2 poses -> only 1 assigned
        let overlap_apps = vec![
            make_app(0, 501, 20, 20, false, false),
            make_app(1, 502, 36, 20, false, false),
            make_app(2, 501, 52, 20, false, false),
        ];
        let res_ov = resolve_pose_instances_v2(&cat, &overlap_apps, cfg);
        assert_eq!(res_ov.len(), 1);
        assert_eq!(res_ov[0].kind, PoseMatchKindV2::Complete);
    }

    #[test]
    fn ir410_diagnostic_dropped_without_tessera() {
        let pose = PoseEntryV2::new(
            99,
            "DiagPose".into(),
            32,
            16,
            PoseOptionsV2::default(),
            vec![
                make_member(1, 0, 0, false, false),
                make_member(2, 16, 0, false, false),
            ],
        );
        let mut apps = vec![
            make_app(0, 1, 20, 40, false, false),
            make_app(1, 2, 36, 40, false, false),
        ];
        apps[1].drawn = false;
        apps[1].drawn_y1 = 40;
        let cfg = PoseFrameConfigV2::default(); // sprite_outcome_available = false
        let diag = diagnose_pose_placement_v2(
            &pose,
            &apps,
            &[false, false],
            &[],
            cfg,
            PosePlacementV2 {
                orientation: OrientationV2::Normal,
                origin_x: 20,
                origin_y: 40,
            },
        );
        assert_eq!(diag.members[0].status, PoseMemberDiagStatusV2::Matched);
        assert_eq!(
            diag.members[1].status,
            PoseMemberDiagStatusV2::NotVisible(PoseNotVisibleReasonV2::DroppedToleranceUnavailable)
        );
        assert_eq!(
            PoseNotVisibleReasonV2::DroppedToleranceUnavailable.label(),
            "no visible: descartado; tolerancia no disponible"
        );
    }

    // --- IR-5.10 / T-18: determinism summary of the Pose fixtures ----------

    const FNV_OFFSET: u64 = 0xcbf2_9ce4_8422_2325;
    const FNV_PRIME: u64 = 0x0000_0100_0000_01b3;

    fn fnv_bytes(h: &mut u64, bytes: &[u8]) {
        for &b in bytes {
            *h ^= u64::from(b);
            *h = h.wrapping_mul(FNV_PRIME);
        }
    }

    /// FNV-1a-64 over the resolved instances, fixed field order and explicit
    /// little-endian widths: identical on every platform (R-19).
    fn digest_results(h: &mut u64, results: &[PoseMatchResultV2]) {
        fnv_bytes(h, &(results.len() as u32).to_le_bytes());
        for r in results {
            fnv_bytes(h, &[r.kind as u8, r.rank, r.orientation as u8]);
            fnv_bytes(h, &r.element_id.to_le_bytes());
            fnv_bytes(h, &r.origin_x.to_le_bytes());
            fnv_bytes(h, &r.origin_y.to_le_bytes());
            fnv_bytes(h, &(r.matched_count as u32).to_le_bytes());
            fnv_bytes(h, &(r.visible_count as u32).to_le_bytes());
            fnv_bytes(h, &r.area_px.to_le_bytes());
            fnv_bytes(h, &(r.claimed_appearances.len() as u32).to_le_bytes());
            for &ai in &r.claimed_appearances {
                fnv_bytes(h, &(ai as u32).to_le_bytes());
            }
            for m in &r.member_matches {
                fnv_bytes(h, &(m.member_index as u32).to_le_bytes());
                let app = m.appearance_index.map_or(u32::MAX, |a| a as u32);
                fnv_bytes(h, &app.to_le_bytes());
                fnv_bytes(h, &(m.undrawn_lines.len() as u32).to_le_bytes());
                for &line in &m.undrawn_lines {
                    fnv_bytes(h, &line.to_le_bytes());
                }
            }
        }
    }

    fn row_pose(id: u64, hashes: &[u64], opts: PoseOptionsV2) -> PoseEntryV2 {
        let members = hashes
            .iter()
            .enumerate()
            .map(|(i, &h)| make_member(h, (i as i16) * 16, 0, false, false))
            .collect::<Vec<_>>();
        let width = (hashes.len() as u16) * 16;
        PoseEntryV2::new(id, format!("P{id}"), width, 16, opts, members)
    }

    fn row_apps(hashes: &[u64], x: i16, y: i16, first_slot: u8) -> Vec<SpriteAppearanceV2> {
        hashes
            .iter()
            .enumerate()
            .map(|(i, &h)| {
                make_app(
                    first_slot + i as u8,
                    h,
                    x + (i as i16) * 16,
                    y,
                    false,
                    false,
                )
            })
            .collect()
    }

    fn pose_fixtures_digest() -> u64 {
        let mut h = FNV_OFFSET;
        let tessera = PoseFrameConfigV2 {
            sprite_outcome_available: true,
            ..PoseFrameConfigV2::default()
        };
        let libretro = PoseFrameConfigV2::default();
        let q50 = PoseOptionsV2 {
            quorum_enabled: true,
            quorum_percent: 50,
            rank: 3,
        };

        // F-5a: repeated hash with the member 0 sprite off-screen (E-7).
        {
            let mut cat = PoseCatalogV2::new();
            cat.add(row_pose(
                10,
                &[777, 778, 779, 777],
                PoseOptionsV2::default(),
            ));
            let apps = row_apps(&[778, 779, 777], -4, 40, 0);
            digest_results(&mut h, &resolve_pose_instances_v2(&cat, &apps, libretro));
        }
        // F-5b / F-5c: two disjoint instances and two overlapping ones.
        {
            let mut cat = PoseCatalogV2::new();
            cat.add(row_pose(1, &[501, 502], q50));
            let mut disjoint = row_apps(&[501, 502], 20, 20, 0);
            disjoint.extend(row_apps(&[501, 502], 120, 20, 2));
            digest_results(
                &mut h,
                &resolve_pose_instances_v2(&cat, &disjoint, libretro),
            );
            let overlap = row_apps(&[501, 502, 501], 20, 20, 0);
            digest_results(&mut h, &resolve_pose_instances_v2(&cat, &overlap, libretro));
        }
        // F-6: a line over the sprite limit (21 in H40, 17 in H32): the last
        // sprite is dropped on every line or only on its lower half.
        for (count, width) in [(21_u8, 320_i16), (17, 256)] {
            // The sprites sit on an 8 px pitch so the whole line fits on screen.
            let hashes: Vec<u64> = (0..u64::from(count)).map(|i| 600 + i).collect();
            let mut cat6 = PoseCatalogV2::new();
            cat6.add(PoseEntryV2::new(
                60 + u64::from(count),
                "F6".into(),
                (u16::from(count) + 1) * 8,
                16,
                PoseOptionsV2::default(),
                hashes
                    .iter()
                    .enumerate()
                    .map(|(i, &hh)| make_member(hh, (i as i16) * 8, 0, false, false))
                    .collect(),
            ));
            let cfg = PoseFrameConfigV2 {
                active_width: width,
                ..tessera
            };
            for partial in [false, true] {
                let mut apps: Vec<SpriteAppearanceV2> = hashes
                    .iter()
                    .enumerate()
                    .map(|(i, &hh)| make_app(i as u8, hh, (i as i16) * 8, 60, false, false))
                    .collect();
                let last = apps.len() - 1;
                for a in &mut apps {
                    a.sprite_outcome_available = true;
                }
                if partial {
                    apps[last].drawn_y1 = 68; // lines 0..7 drawn, 8..15 dropped
                    apps[last].partial_line_drop = true;
                } else {
                    apps[last].drawn = false;
                    apps[last].drawn_y1 = 60;
                    apps[last].excused_by_outcome = true;
                }
                digest_results(&mut h, &resolve_pose_instances_v2(&cat6, &apps, cfg));
            }
        }
        // F-7: the same fully dropped sprite with and without SPRITE_OUTCOME.
        {
            let mut cat = PoseCatalogV2::new();
            cat.add(row_pose(30, &[1, 2, 3, 4, 5], PoseOptionsV2::default()));
            for cfg in [tessera, libretro] {
                let mut apps = row_apps(&[1, 2, 3, 4, 5], 20, 40, 0);
                apps[4].drawn = false;
                apps[4].drawn_y1 = 40;
                apps[4].sprite_outcome_available = cfg.sprite_outcome_available;
                apps[4].excused_by_outcome = cfg.sprite_outcome_available;
                digest_results(&mut h, &resolve_pose_instances_v2(&cat, &apps, cfg));
            }
        }
        h
    }

    /// Pinned on Windows x64 (IR-5.10); `linux-quality` must give the same
    /// value (IR-5.11).
    const EXPECTED_POSE_FIXTURES_DIGEST: u64 = 0x6752_0831_f3b1_67bc;

    #[test]
    fn ir510_pose_fixture_digest() {
        let first = pose_fixtures_digest();
        let second = pose_fixtures_digest();
        println!("pose fixtures digest = {first:#018x}");
        assert_eq!(first, second, "two runs give the same digest");
        assert_eq!(
            first, EXPECTED_POSE_FIXTURES_DIGEST,
            "IR-5.10 / T-18: pose fixtures digest equals the pinned summary"
        );
    }

    /// F-11-like frame for IR-8.07: 1024 Poses of 1 to 4 sprites from 160
    /// contents and 80 sprites on screen.
    fn ir807_fixture() -> (Vec<PoseEntryV2>, Vec<SpriteAppearanceV2>) {
        let mut seed = 0x014E07u64;
        let mut next = move || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed
        };
        let pool: Vec<u64> = (0..160).map(|_| next() | 1).collect();
        let mut poses = Vec::new();
        let mut groups = Vec::new();
        for p in 0..1024u64 {
            let n = 1 + (next() % 4) as usize;
            let hashes: Vec<u64> = (0..n).map(|_| pool[(next() % 160) as usize]).collect();
            let opts = if next() % 5 == 0 {
                PoseOptionsV2 {
                    quorum_enabled: true,
                    quorum_percent: 80,
                    ..PoseOptionsV2::default()
                }
            } else {
                PoseOptionsV2::default()
            };
            poses.push(row_pose(0xE000 + p, &hashes, opts));
            if p % 8 == 0 {
                groups.push(hashes);
            }
        }
        let mut apps = Vec::new();
        let mut g = 0usize;
        while apps.len() < 80 {
            let hashes = &groups[g % groups.len()];
            let x = 16 + ((g * 37) % 240) as i16;
            let y = 16 + ((g * 53) % 160) as i16;
            let take = hashes.len().min(80 - apps.len());
            apps.extend(row_apps(&hashes[..take], x, y, apps.len() as u8));
            g += 1;
        }
        (poses, apps)
    }

    #[test]
    fn ir807_shared_sprite_index_gives_the_same_candidates() {
        let (poses, apps) = ir807_fixture();
        let consumed = vec![false; apps.len()];
        let cfg = PoseFrameConfigV2::default();
        let index = SpriteFrameIndexV2::new(&apps, &consumed);
        let mut found = 0;
        for pose in &poses {
            let per_pose = match_pose_candidates_v2(pose, &apps, &consumed, cfg);
            let shared = match_pose_candidates_indexed_v2(pose, &apps, &consumed, cfg, &index);
            assert_eq!(per_pose, shared, "pose {:#x}", pose.id);
            found += shared.len();
        }
        assert!(found > 0, "the fixture recognizes some Poses");
    }

    /// IR-8.07 measurement (release): `cargo test --release -p ayther_core
    /// ir807_bench -- --ignored --nocapture`.
    #[test]
    #[ignore = "measurement, run on demand in release"]
    fn ir807_bench_shared_sprite_index() {
        let (poses, apps) = ir807_fixture();
        let consumed = vec![false; apps.len()];
        let cfg = PoseFrameConfigV2::default();
        let frames = 200;
        let median = |mut v: Vec<f64>| {
            v.sort_by(f64::total_cmp);
            v[v.len() / 2]
        };
        let p95 = |mut v: Vec<f64>| {
            v.sort_by(f64::total_cmp);
            v[(v.len() * 95) / 100]
        };
        for run in 0..5 {
            let mut per_pose_ms = Vec::new();
            let mut shared_ms = Vec::new();
            for _ in 0..frames {
                let t0 = std::time::Instant::now();
                let mut a = 0;
                for pose in &poses {
                    a += match_pose_candidates_v2(pose, &apps, &consumed, cfg).len();
                }
                let t1 = std::time::Instant::now();
                let index = SpriteFrameIndexV2::new(&apps, &consumed);
                let mut b = 0;
                for pose in &poses {
                    b +=
                        match_pose_candidates_indexed_v2(pose, &apps, &consumed, cfg, &index).len();
                }
                let t2 = std::time::Instant::now();
                assert_eq!(a, b);
                per_pose_ms.push((t1 - t0).as_secs_f64() * 1e3);
                shared_ms.push((t2 - t1).as_secs_f64() * 1e3);
            }
            println!(
                "IR-8.07 poses run {}: index per Pose p50 {:.4} ms p95 {:.4} ms; shared index p50 {:.4} ms p95 {:.4} ms",
                run + 1,
                median(per_pose_ms.clone()),
                p95(per_pose_ms),
                median(shared_ms.clone()),
                p95(shared_ms)
            );
        }
    }
}
