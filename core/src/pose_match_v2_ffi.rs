//! C ABI of the v2 Pose matcher (spec 014, IR-5.05d).
//!
//! The session builds the catalog once per pack and resolves every frame's
//! sprite appearances through it. Results carry the claimed appearances as
//! indices into the caller's array, flattened in a second buffer.

use crate::pose_match_v2::{
    PoseCatalogV2, PoseEntryV2, PoseFrameConfigV2, PoseMatchKindV2, PoseMemberV2, PoseOptionsV2,
    SpriteAppearanceV2, resolve_pose_instances_v2,
};

/// Opaque v2 Pose catalog.
pub struct AytherPoseCatalogV2(PoseCatalogV2);

/// One member of a v2 Pose, as the pack carries it.
#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct AytherPoseMemberV2 {
    /// Flip-invariant v2 sprite hash (with the dimensions).
    pub hash: u64,
    /// Offset from the Pose origin in pixels.
    pub dx: i16,
    /// Offset from the Pose origin in pixels.
    pub dy: i16,
    /// Width in tiles (1..=4).
    pub w_tiles: u8,
    /// Height in tiles (1..=4).
    pub h_tiles: u8,
    /// Captured horizontal flip (0/1).
    pub h_flip: u8,
    /// Captured vertical flip (0/1).
    pub v_flip: u8,
    /// 1 when every tile of the member is transparent (R-3).
    pub transparent: u8,
}

/// One observed sprite of the frame.
#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct AytherSpriteAppearanceV2 {
    /// Flip-invariant v2 sprite hash.
    pub hash: u64,
    /// Screen X in pixels.
    pub screen_x: i16,
    /// Screen Y in pixels.
    pub screen_y: i16,
    /// First drawn line, `[drawn_y0, drawn_y1)` in screen pixels (DT-2).
    pub drawn_y0: i16,
    /// End of the drawn lines.
    pub drawn_y1: i16,
    /// SAT slot.
    pub slot: u8,
    /// Width in tiles.
    pub w_tiles: u8,
    /// Height in tiles.
    pub h_tiles: u8,
    /// Observed horizontal flip (0/1).
    pub h_flip: u8,
    /// Observed vertical flip (0/1).
    pub v_flip: u8,
    /// Palette (ignored by the Pose matcher, R-8).
    pub palette: u8,
    /// 1 when all its tiles are transparent.
    pub transparent: u8,
    /// 1 when drawn on at least one line.
    pub drawn: u8,
    /// 1 when drawn on some lines and dropped on others (R-10).
    pub partial_line_drop: u8,
    /// 1 when `SPRITE_OUTCOME` excuses it (dropped or masked on every line).
    pub excused_by_outcome: u8,
}

/// One resolved Pose instance.
#[repr(C)]
#[derive(Copy, Clone, Debug, Default)]
pub struct AytherPoseMatchV2 {
    /// Pose element id.
    pub element_id: u64,
    /// Origin X in screen pixels.
    pub origin_x: i16,
    /// Origin Y in screen pixels.
    pub origin_y: i16,
    /// Bounding box of the Pose in pixels.
    pub width_px: u16,
    /// Bounding box of the Pose in pixels.
    pub height_px: u16,
    /// Matched significant members.
    pub matched_count: u32,
    /// Visible significant members.
    pub visible_count: u32,
    /// First claimed appearance in the flattened claims buffer.
    pub claimed_first: u32,
    /// Number of claimed appearances.
    pub claimed_count: u32,
    /// Rank (Pose 3, Keyframe 4).
    pub rank: u8,
    /// 1 = complete, 0 = partial by quorum.
    pub complete: u8,
    /// Orientation (0 normal, 1 H, 2 V, 3 HV).
    pub orientation: u8,
    /// 1 when the quorum rule is enabled for this Pose.
    pub quorum_enabled: u8,
    /// Quorum threshold (50..=100).
    pub quorum_percent: u8,
}

#[unsafe(no_mangle)]
/// Allocates an empty v2 Pose catalog.
pub extern "C" fn ayther_pose_catalog_v2_new() -> *mut AytherPoseCatalogV2 {
    Box::into_raw(Box::new(AytherPoseCatalogV2(PoseCatalogV2::new())))
}

#[unsafe(no_mangle)]
/// Frees a v2 Pose catalog.
/// # Safety
///
/// `catalog` must be null or a pointer returned by `ayther_pose_catalog_v2_new`
/// that was not freed yet.
pub unsafe extern "C" fn ayther_pose_catalog_v2_free(catalog: *mut AytherPoseCatalogV2) {
    if !catalog.is_null() {
        // SAFETY: the caller passes a live pointer from `_new`, freed once.
        drop(unsafe { Box::from_raw(catalog) });
    }
}

#[unsafe(no_mangle)]
/// Adds one Pose to the catalog. Returns false on a null pointer or no members.
/// # Safety
///
/// `catalog` must be live; `members` must point to `n` readable members.
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn ayther_pose_catalog_v2_add(
    catalog: *mut AytherPoseCatalogV2,
    id: u64,
    width_px: u16,
    height_px: u16,
    rank: u8,
    quorum_enabled: u8,
    quorum_percent: u8,
    members: *const AytherPoseMemberV2,
    n: u32,
) -> bool {
    if catalog.is_null() || members.is_null() || n == 0 {
        return false;
    }
    // SAFETY: the caller guarantees `n` readable members at `members`.
    let raw = unsafe { std::slice::from_raw_parts(members, n as usize) };
    let members = raw
        .iter()
        .map(|m| PoseMemberV2 {
            hash: m.hash,
            w_tiles: m.w_tiles,
            h_tiles: m.h_tiles,
            h_flip: m.h_flip != 0,
            v_flip: m.v_flip != 0,
            dx: m.dx,
            dy: m.dy,
            transparent: m.transparent != 0,
        })
        .collect();
    let options = PoseOptionsV2 {
        quorum_enabled: quorum_enabled != 0,
        quorum_percent: quorum_percent.clamp(1, 100),
        rank,
    };
    // SAFETY: `catalog` is live and exclusively borrowed for this call.
    let catalog = unsafe { &mut (*catalog).0 };
    catalog.add(PoseEntryV2::new(
        id,
        String::new(),
        width_px,
        height_px,
        options,
        members,
    ));
    true
}

#[unsafe(no_mangle)]
/// Number of Poses in the catalog (0 for null).
/// # Safety
///
/// `catalog` must be null or live.
pub unsafe extern "C" fn ayther_pose_catalog_v2_len(catalog: *const AytherPoseCatalogV2) -> u32 {
    if catalog.is_null() {
        return 0;
    }
    // SAFETY: `catalog` is live.
    unsafe { (*catalog).0.entries().len() as u32 }
}

#[unsafe(no_mangle)]
/// Resolves the disjoint Pose instances of one frame (RF-6, R-12). Writes up
/// to `match_cap` instances and their claimed appearance indices (up to
/// `claimed_cap`, flattened). Returns the number of instances written; an
/// instance whose claims do not fit is not written.
/// # Safety
///
/// `catalog` must be live; `apps` must point to `n_apps` readable appearances;
/// `out_matches` and `out_claimed` must be writable for their capacities.
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn ayther_pose_resolve_v2(
    catalog: *const AytherPoseCatalogV2,
    apps: *const AytherSpriteAppearanceV2,
    n_apps: u32,
    active_width: i16,
    active_height: i16,
    sprite_outcome_available: u8,
    out_matches: *mut AytherPoseMatchV2,
    match_cap: u32,
    out_claimed: *mut u32,
    claimed_cap: u32,
) -> u32 {
    if catalog.is_null() || out_matches.is_null() || out_claimed.is_null() {
        return 0;
    }
    let raw: &[AytherSpriteAppearanceV2] = if apps.is_null() || n_apps == 0 {
        &[]
    } else {
        // SAFETY: the caller guarantees `n_apps` readable appearances.
        unsafe { std::slice::from_raw_parts(apps, n_apps as usize) }
    };
    let outcome = sprite_outcome_available != 0;
    let appearances: Vec<SpriteAppearanceV2> = raw
        .iter()
        .map(|a| SpriteAppearanceV2 {
            slot: a.slot,
            hash: a.hash,
            w_tiles: a.w_tiles,
            h_tiles: a.h_tiles,
            h_flip: a.h_flip != 0,
            v_flip: a.v_flip != 0,
            screen_x: a.screen_x,
            screen_y: a.screen_y,
            palette: a.palette,
            transparent: a.transparent != 0,
            drawn: a.drawn != 0,
            drawn_y0: a.drawn_y0,
            drawn_y1: a.drawn_y1,
            partial_line_drop: a.partial_line_drop != 0,
            sprite_outcome_available: outcome,
            excused_by_outcome: a.excused_by_outcome != 0,
        })
        .collect();
    let cfg = PoseFrameConfigV2 {
        active_width,
        active_height,
        sprite_outcome_available: outcome,
    };
    // SAFETY: `catalog` is live.
    let catalog = unsafe { &(*catalog).0 };
    let results = resolve_pose_instances_v2(catalog, &appearances, cfg);

    // SAFETY: the caller guarantees writable buffers of these capacities.
    let matches = unsafe { std::slice::from_raw_parts_mut(out_matches, match_cap as usize) };
    let claimed = unsafe { std::slice::from_raw_parts_mut(out_claimed, claimed_cap as usize) };
    let mut written = 0usize;
    let mut used = 0usize;
    for r in &results {
        if written >= matches.len() || used + r.claimed_appearances.len() > claimed.len() {
            break;
        }
        let entry = catalog.entries().iter().find(|e| e.id == r.element_id);
        let (w, h, opts) = entry.map_or((0, 0, PoseOptionsV2::default()), |e| {
            (e.width_px, e.height_px, e.options)
        });
        for (k, &ai) in r.claimed_appearances.iter().enumerate() {
            claimed[used + k] = ai as u32;
        }
        matches[written] = AytherPoseMatchV2 {
            element_id: r.element_id,
            origin_x: r.origin_x,
            origin_y: r.origin_y,
            width_px: w,
            height_px: h,
            matched_count: r.matched_count as u32,
            visible_count: r.visible_count as u32,
            claimed_first: used as u32,
            claimed_count: r.claimed_appearances.len() as u32,
            rank: r.rank,
            complete: u8::from(r.kind == PoseMatchKindV2::Complete),
            orientation: r.orientation as u8,
            quorum_enabled: u8::from(opts.quorum_enabled),
            quorum_percent: opts.quorum_percent,
        };
        used += r.claimed_appearances.len();
        written += 1;
    }
    written as u32
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ffi_round_trip_resolves_one_pose() {
        let cat = ayther_pose_catalog_v2_new();
        let members = [
            AytherPoseMemberV2 {
                hash: 11,
                w_tiles: 2,
                h_tiles: 2,
                ..Default::default()
            },
            AytherPoseMemberV2 {
                hash: 22,
                dx: 16,
                w_tiles: 2,
                h_tiles: 2,
                ..Default::default()
            },
        ];
        // SAFETY: live catalog and a 2-member array.
        assert!(unsafe {
            ayther_pose_catalog_v2_add(cat, 7, 32, 16, 3, 0, 100, members.as_ptr(), 2)
        });
        // SAFETY: live catalog.
        assert_eq!(unsafe { ayther_pose_catalog_v2_len(cat) }, 1);
        let app = |hash: u64, x: i16, slot: u8| AytherSpriteAppearanceV2 {
            hash,
            screen_x: x,
            screen_y: 40,
            drawn_y0: 40,
            drawn_y1: 56,
            slot,
            w_tiles: 2,
            h_tiles: 2,
            drawn: 1,
            ..Default::default()
        };
        let apps = [app(99, 0, 0), app(11, 100, 1), app(22, 116, 2)];
        let mut out = [AytherPoseMatchV2::default(); 4];
        let mut claimed = [0u32; 8];
        // SAFETY: live catalog, readable apps and writable outputs.
        let n = unsafe {
            ayther_pose_resolve_v2(
                cat,
                apps.as_ptr(),
                3,
                320,
                224,
                0,
                out.as_mut_ptr(),
                4,
                claimed.as_mut_ptr(),
                8,
            )
        };
        assert_eq!(n, 1);
        assert_eq!(out[0].element_id, 7);
        assert_eq!(out[0].complete, 1);
        assert_eq!((out[0].origin_x, out[0].origin_y), (100, 40));
        assert_eq!((out[0].width_px, out[0].height_px), (32, 16));
        assert_eq!(&claimed[..out[0].claimed_count as usize], &[1, 2]);
        // SAFETY: frees the catalog created above once.
        unsafe { ayther_pose_catalog_v2_free(cat) };
    }
}
