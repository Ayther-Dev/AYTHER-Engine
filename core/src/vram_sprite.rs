//! Sprite discovery, identity, grouping, and substitution from Mega Drive VRAM.
//!
//! The module decodes the VDP sprite table, hashes position-independent tile
//! content, groups poses and animations, and resolves authored sprite assets.

// ---------------------------------------------------------------------------
// vram_sprite.rs — Sprite-layer detection from Mega Drive VRAM.
//
// The MD VDP Sprite Attribute Table (SAT) lives inside VRAM at a base address
// set by VDP register $5.  For the most common Genesis Plus GX H40 mode
// (320-pixel wide) the SAT starts at 0xD800.
//
// Unlike TileHasher (which fingerprints the rendered framebuffer), SpriteHasher
// reads raw VRAM tile patterns to produce *position-independent* hashes: the
// same sprite character has the same hash whether it is at x=100 or x=200.
//
// ## SAT entry layout (8 bytes, big-endian words)
//
//   Word 0:  bits 9-0  = Y screen position (–128 offset, so 0x80 = top)
//   Word 1:  bits 11-10 = width-1, bits 9-8 = height-1, bits 6-0 = link
//            Encoded as: (width-1)<<10 | (height-1)<<8 | link
//
//   The actual byte layout per Sega MD hardware manual:
//     Byte 0: Y[8] (MSB)     Byte 1: Y[7:0]       ← 9-bit signed Y
//     Byte 2: 0000 WW HH  where WW = width-1 and HH = height-1
//     Byte 3: Link (7 bits: index of next sprite in chain)
//     Byte 4: P R HF VF palette[1:0] tile_hi[10]
//             (P=priority, R=reserved, HF=hflip, VF=vflip, tile MSBs)
//     Byte 5: tile_lo[7:0]   ← lower 8 bits of tile index
//     Byte 6: X[8] (MSB)     Byte 7: X[7:0]        ← 9-bit signed X
//
// Combined 11-bit tile index = (byte4[3:0] << 8) | byte5[7:0]
//
// ## Hash computation
//
// We hash the VRAM tile data for each tile in the sprite's pattern, after
// normalising for h-flip (pixel reversal).  This makes the hash stable
// across palette changes (luma quantisation, same as TileHasher) and
// positional changes (we don't include X/Y in the hash).
// ---------------------------------------------------------------------------

use crate::state_codec::{StateReader, StateWriter};
use std::collections::{HashMap, HashSet, VecDeque};
use xxhash_rust::xxh3::xxh3_64;

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

/// SAT base address in VRAM for H40 (320px) mode.
/// This is *one* common value, but the real base is set by VDP register $5 and
/// varies by game/mode — do not rely on it. Kept for the unit tests, which place
/// a synthetic SAT here. Production code should pass [`SAT_AUTODETECT`].
pub const SAT_BASE_H40: usize = 0xD800;

/// Sentinel `sat_base` for [`SpriteHasher::process_vram`]: instead of trusting a
/// fixed address, scan VRAM and recover the SAT base from the sprite link chain.
///
/// The MD SAT base = `(VDP reg $5 & mask) << 9` and differs per game (and between
/// H32/H40), so any hardcoded constant detects sprites for at most a subset of
/// titles. genesis_plus_gx does not expose reg $5 over the libretro memory API,
/// so we derive the base from VRAM structure instead (see [`SpriteHasher::detect_sat_base`]).
pub const SAT_AUTODETECT: usize = usize::MAX;

/// Each sprite entry is 8 bytes.
pub const SAT_ENTRY_SIZE: usize = 8;

/// Maximum sprites in H40 mode.
pub const MAX_SPRITES_H40: usize = 80;

/// Each tile in VRAM is 32 bytes (8×8 pixels, 4bpp = 2 pixels/byte).
pub const VRAM_TILE_BYTES: usize = 32;

/// Screen offset added to stored X/Y coordinates.
pub const SPRITE_COORD_OFFSET: i16 = 128;

/// Returns whether a sprite lies completely outside the hasher's scan bounds.
///
/// The bounds include an H40-sized screen plus one tile of slack, allowing both
/// raw-coordinate parked sprites and stale entries beyond the right or lower edge
/// to be rejected consistently by [`SpriteHasher::process_vram`] and
/// [`SpriteHasher::process_parsed_sprites`]. Pose matching separately uses the
/// active display area's stricter visible bounds.
pub fn offscreen_discarded(x: i16, y: i16, w_tiles: u8, h_tiles: u8) -> bool {
    x <= -(w_tiles as i16 * 8) || y <= -(h_tiles as i16 * 8) || x >= 336 || y >= 240
}

// ---------------------------------------------------------------------------
// Public types
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// AnimationGrouper — detects animation cycles from SAT slot history
//
// Each SAT slot (0-79) is tracked over a rolling window of ANIM_WINDOW frames.
// If ≥ ANIM_MIN_DISTINCT different hashes appear at the same slot (each at
// least ANIM_MIN_OCCURRENCES times), they are considered animation frames of
// the same character and receive a shared group_id.
//
// group_id = xxhash3_64(sorted_member_hashes) — deterministic and stable as
// long as the animation set doesn't change.  group_id == 0 means ungrouped.
//
// Groups are recomputed every ANIM_RECOMPUTE_PERIOD frames to amortise cost.
// With 80 slots × 64-frame windows the recompute is ~5 120 hash accesses —
// completely negligible at 60 fps.
// ---------------------------------------------------------------------------

const ANIM_WINDOW: usize = 64; // frames of rolling history per slot
const ANIM_MIN_DISTINCT: usize = 2; // need ≥2 distinct hashes to form a group
const ANIM_MIN_OCCURRENCES: u32 = 2; // each hash must appear ≥2× in the window
const ANIM_RECOMPUTE_PERIOD: u64 = 16; // recompute every N frames

/// One frame (pose) of a detected animation clip: the pose hash + how long it is
/// held, in game frames (ticks). C-S1.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AnimFrame {
    /// Stable pose hash.
    pub pose: u64,
    /// Number of emulated frames for which the pose is held.
    pub duration: u16,
}

/// A detected animation clip: the ordered sequence of poses (each with its
/// per-frame duration) that cycle at one SAT slot, plus whether it loops.
///
/// `id` equals the `anim_group_id` (xxhash of the sorted member set) so it is
/// stable across sessions and matches the occurrences' `anim_group_id`. The frame
/// order is canonicalised — rotated to start at the smallest pose hash — so it is
/// deterministic regardless of where the rolling window happened to start. C-S1.
#[derive(Clone, Debug)]
pub struct AnimationClip {
    /// Stable animation-group identifier.
    pub id: u64,
    /// Ordered poses and their observed durations.
    pub frames: Vec<AnimFrame>,
    /// Whether the observed sequence returns to its first pose.
    pub looping: bool,
}

struct AnimationGrouper {
    /// SAT slot index → ring buffer of hashes seen at that slot (capped at ANIM_WINDOW).
    slot_histories: HashMap<u8, VecDeque<u64>>,
    frame_counter: u64,
    /// Stable cache: hash → group_id (0 = ungrouped).
    /// Updated every ANIM_RECOMPUTE_PERIOD frames.
    hash_to_group: HashMap<u64, u64>,
    /// Ordered clip per group (sequence + duration + looping), rebuilt on
    /// recompute. Keyed by group_id; first-seen wins (matches hash_to_group). C-S1.
    group_to_clip: HashMap<u64, AnimationClip>,
    /// Deterministic enumeration order for the FFI (sorted by id). C-S1.
    clip_list: Vec<AnimationClip>,
}

impl AnimationGrouper {
    fn new() -> Self {
        Self {
            slot_histories: HashMap::new(),
            frame_counter: 0,
            hash_to_group: HashMap::new(),
            group_to_clip: HashMap::new(),
            clip_list: Vec::new(),
        }
    }

    /// Record that `hash` was seen at SAT `slot`.
    fn record(&mut self, slot: u8, hash: u64) {
        let hist = self.slot_histories.entry(slot).or_default();
        hist.push_back(hash);
        if hist.len() > ANIM_WINDOW {
            hist.pop_front();
        }
    }

    /// Advance the internal frame counter; triggers a group recompute every
    /// ANIM_RECOMPUTE_PERIOD frames.
    fn advance_frame(&mut self) {
        self.frame_counter += 1;
        if self.frame_counter.is_multiple_of(ANIM_RECOMPUTE_PERIOD) {
            self.recompute();
        }
    }

    /// Recompute the hash→group_id cache from current slot histories.
    fn recompute(&mut self) {
        self.hash_to_group.clear();
        self.group_to_clip.clear();

        // Spec 002 (BR-115b, RNF-1): slots in ascending order, so a hash that
        // cycles in two slots gets the group of the lowest one in every
        // instance — HashMap order depends on the per-instance random seed.
        let mut slots: Vec<u8> = self.slot_histories.keys().copied().collect();
        slots.sort_unstable();
        for slot in slots {
            let hist = &self.slot_histories[&slot];
            // Count occurrences of each distinct hash in this slot's window.
            let mut counts: HashMap<u64, u32> = HashMap::new();
            for &hash in hist {
                *counts.entry(hash).or_insert(0) += 1;
            }

            // Collect hashes that appear often enough.
            let mut members: Vec<u64> = counts
                .into_iter()
                .filter(|(_, cnt)| *cnt >= ANIM_MIN_OCCURRENCES)
                .map(|(h, _)| h)
                .collect();

            if members.len() < ANIM_MIN_DISTINCT {
                continue; // single (static) sprite — not an animation
            }

            // Group ID = xxhash3_64 of the sorted member set → deterministic.
            members.sort_unstable();
            let raw: Vec<u8> = members.iter().flat_map(|h| h.to_le_bytes()).collect();
            let group_id = xxh3_64(&raw);

            for &hash in &members {
                // First-seen wins: a hash cycling through two slots keeps its
                // first group assignment (edge case, should be rare).
                self.hash_to_group.entry(hash).or_insert(group_id);
            }

            // C-S1: consolidate the ordered clip (sequence + timing) from this
            // slot's history. First-seen wins, mirroring hash_to_group above.
            if !self.group_to_clip.contains_key(&group_id)
                && let Some(clip) = consolidate_clip(group_id, hist)
            {
                self.group_to_clip.insert(group_id, clip);
            }
        }

        // Deterministic enumeration order (sorted by id) for the FFI. C-S1.
        self.clip_list = self.group_to_clip.values().cloned().collect();
        self.clip_list.sort_by_key(|c| c.id);
    }

    /// Return the group_id for `hash`, or 0 if it is not yet grouped.
    fn group_id_for(&self, hash: u64) -> u64 {
        *self.hash_to_group.get(&hash).unwrap_or(&0)
    }

    /// Detected animation clips (C-S1), in deterministic order (sorted by id).
    /// Empty until the grouper has warmed up (ANIM_RECOMPUTE_PERIOD frames).
    fn clips(&self) -> &[AnimationClip] {
        &self.clip_list
    }

    /// Wipe all accumulated history/groups/clips. Called when (re)starting clip
    /// generation so the result reflects only the recording being scanned (C-S5).
    fn reset(&mut self) {
        self.slot_histories.clear();
        self.frame_counter = 0;
        self.hash_to_group.clear();
        self.group_to_clip.clear();
        self.clip_list.clear();
    }

    /// Writes every value that decides later groupings, in a deterministic
    /// order (spec 002, contracts.md C4 `animation_grouper`).
    fn save(&self, w: &mut StateWriter) {
        w.u64(self.frame_counter);
        let mut slots: Vec<(&u8, &VecDeque<u64>)> = self.slot_histories.iter().collect();
        slots.sort_unstable_by_key(|(slot, _)| **slot);
        w.count(slots.len());
        for (slot, hist) in slots {
            w.u8(*slot);
            w.count(hist.len());
            for hash in hist {
                w.u64(*hash);
            }
        }
        let mut groups: Vec<(&u64, &u64)> = self.hash_to_group.iter().collect();
        groups.sort_unstable();
        w.count(groups.len());
        for (hash, group) in groups {
            w.u64(*hash);
            w.u64(*group);
        }
        // `clip_list` is `group_to_clip` sorted by id: it is rebuilt on restore.
        w.count(self.clip_list.len());
        for clip in &self.clip_list {
            w.u64(clip.id);
            w.count(clip.frames.len());
            for frame in &clip.frames {
                w.u64(frame.pose);
                w.u16(frame.duration);
            }
            w.bool(clip.looping);
        }
    }

    /// Reads a grouper written by [`Self::save`], rejecting values the
    /// grouper itself could not have produced.
    fn parse(r: &mut StateReader<'_>) -> Option<Self> {
        let mut g = Self::new();
        g.frame_counter = r.u64()?;
        let n_slots = r.count(MAX_SPRITES_H40)?;
        for _ in 0..n_slots {
            let slot = r.u8()?;
            if usize::from(slot) >= MAX_SPRITES_H40 {
                return None;
            }
            let n = r.count(ANIM_WINDOW)?;
            let mut hist = VecDeque::with_capacity(n);
            for _ in 0..n {
                hist.push_back(r.u64()?);
            }
            if g.slot_histories.insert(slot, hist).is_some() {
                return None;
            }
        }
        let n_groups = r.count(MAX_SPRITES_H40 * ANIM_WINDOW)?;
        for _ in 0..n_groups {
            let hash = r.u64()?;
            let group = r.u64()?;
            if g.hash_to_group.insert(hash, group).is_some() {
                return None;
            }
        }
        let n_clips = r.count(MAX_SPRITES_H40)?;
        for _ in 0..n_clips {
            let id = r.u64()?;
            let n_frames = r.count(ANIM_WINDOW)?;
            let mut frames = Vec::with_capacity(n_frames);
            for _ in 0..n_frames {
                frames.push(AnimFrame {
                    pose: r.u64()?,
                    duration: r.u16()?,
                });
            }
            let looping = r.bool()?;
            let clip = AnimationClip {
                id,
                frames,
                looping,
            };
            if g.group_to_clip.insert(id, clip).is_some() {
                return None;
            }
        }
        g.clip_list = g.group_to_clip.values().cloned().collect();
        g.clip_list.sort_by_key(|c| c.id);
        Some(g)
    }
}

/// Consolidate one SAT slot's rolling hash history into an ordered animation clip
/// — the missing "phase" the §4 plan calls for (the set is known; this adds order
/// + timing). C-S1.
///
/// Pipeline:
///   1. Run-length encode the per-frame history → runs of `(pose, frames_held)`.
///   2. Find the smallest *clean period* of the pose sequence (the repeating
///      cycle). Falls back to distinct-poses-in-first-seen-order when the history
///      is too noisy to be cleanly periodic.
///   3. Duration per pose = the mode of its **interior** run lengths (the first
///      and last runs are usually truncated by the rolling window, so they are
///      excluded unless that leaves no sample).
///   4. Rotate the cycle to start at the smallest pose hash → deterministic order
///      independent of the window's phase.
///
/// Returns `None` when the history is not a real cycle (fewer than two distinct
/// consecutive poses).
fn consolidate_clip(group_id: u64, hist: &VecDeque<u64>) -> Option<AnimationClip> {
    if hist.len() < 2 {
        return None;
    }

    // 1. Run-length encode.
    let mut runs: Vec<(u64, u32)> = Vec::new();
    for &h in hist {
        match runs.last_mut() {
            Some(last) if last.0 == h => last.1 += 1,
            _ => runs.push((h, 1)),
        }
    }
    if runs.len() < 2 {
        return None;
    } // a single pose held → static, not a cycle
    let last_idx = runs.len() - 1;
    let poses: Vec<u64> = runs.iter().map(|r| r.0).collect();
    let n = poses.len();

    // 1b. Rechazar slots casi-estáticos: si UNA pose acapara >70% de la ventana es
    // un sprite casi-quieto con poses transitorias (flicker de 1 frame), no una
    // animación real. Filtra la basura tipo [1t,1t,…,54t] que ensuciaba la lista.
    let total: u32 = runs.iter().map(|(_, l)| *l).sum();
    let mut by_pose: HashMap<u64, u32> = HashMap::new();
    for &(h, l) in &runs {
        *by_pose.entry(h).or_insert(0) += l;
    }
    let dominant = by_pose.values().copied().max().unwrap_or(0);
    if dominant * 10 > total * 7 {
        return None;
    }

    // 2. Smallest clean period (≥2 distinct poses) over the run sequence.
    let mut period = 0usize;
    'outer: for p in 1..=n / 2 {
        for i in 0..n - p {
            if poses[i] != poses[i + p] {
                continue 'outer;
            }
        }
        let distinct: std::collections::HashSet<u64> = poses[..p].iter().copied().collect();
        if distinct.len() >= 2 {
            period = p;
            break;
        }
    }
    let cycle_poses: Vec<u64> = if period > 0 {
        poses[..period].to_vec()
    } else {
        // Fallback: distinct poses in first-seen order (dedup, keep order).
        let mut seen = std::collections::HashSet::new();
        poses.iter().copied().filter(|h| seen.insert(*h)).collect()
    };
    if cycle_poses.len() < 2 {
        return None;
    }

    // 3. Duration per pose: mode of interior runs (fallback: all runs of the pose).
    let dur_for = |pose: u64| -> u16 {
        let mut samples: Vec<u32> = runs
            .iter()
            .enumerate()
            .filter(|(i, (h, _))| *h == pose && *i != 0 && *i != last_idx)
            .map(|(_, (_, l))| *l)
            .collect();
        if samples.is_empty() {
            samples = runs
                .iter()
                .filter(|(h, _)| *h == pose)
                .map(|(_, l)| *l)
                .collect();
        }
        // Mode; on a tie prefer the smaller length (deterministic).
        let mut counts: HashMap<u32, u32> = HashMap::new();
        for s in samples {
            *counts.entry(s).or_insert(0) += 1;
        }
        let mut best: (u32, u32) = (0, 1); // (count, len)
        for (&len, &cnt) in &counts {
            if cnt > best.0 || (cnt == best.0 && len < best.1) {
                best = (cnt, len);
            }
        }
        best.1.clamp(1, u16::MAX as u32) as u16
    };

    // 4. Rotate to start at the smallest pose hash (phase-independent order).
    let start = cycle_poses
        .iter()
        .enumerate()
        .min_by_key(|(_, h)| **h)
        .map(|(i, _)| i)
        .unwrap_or(0);
    let len = cycle_poses.len();
    let frames: Vec<AnimFrame> = (0..len)
        .map(|k| {
            let pose = cycle_poses[(start + k) % len];
            AnimFrame {
                pose,
                duration: dur_for(pose),
            }
        })
        .collect();

    // Un período LIMPIO ya implica que la secuencia se repite → es un loop. Antes
    // se exigía ver 2 ciclos completos (n >= 2*period), pero si la ventana captura
    // 1.x ciclos el período igual está y el clip SÍ loopea (la caminata real caía
    // por esto, marcada como no-loop).
    let looping = period > 0;
    Some(AnimationClip {
        id: group_id,
        frames,
        looping,
    })
}

// ---------------------------------------------------------------------------
// Public types
// ---------------------------------------------------------------------------

/// One detected sprite occurrence this frame.
///
/// `hash` is stable for the same sprite pattern regardless of screen position,
/// flip state normalisation, or palette selection.
/// `screen_x` and `screen_y` are the top-left pixel corner of the sprite.
/// `anim_group_id` is non-zero when this hash has been identified as part of
/// an animation cycle (multiple hashes cycling at the same SAT slot).  All
/// frames of the same animation share the same `anim_group_id`.
#[derive(Clone, Debug)]
pub struct SpriteOccurrence {
    /// Palette- and flip-independent sprite pattern hash.
    pub hash: u64,
    /// Animation group — non-zero once the grouper has seen enough history.
    /// Frames of the same animation share this value.  0 = ungrouped.
    pub anim_group_id: u64,
    /// Sprite width in tiles (1–4).
    pub w_tiles: u8,
    /// Sprite height in tiles (1–4).
    pub h_tiles: u8,
    /// Top-left X in screen pixels.
    pub screen_x: i16,
    /// Top-left Y in screen pixels.
    pub screen_y: i16,
    /// SAT link field (index of the next sprite in the chain, 0–127). The
    /// strongest metasprite grouping hint — games chain an entity's sprites
    /// with consecutive links. (R1.5)
    pub link: u8,
    /// Palette index (0–3) from the VDP sprite attributes. Secondary grouping
    /// hint (members of one entity usually share a palette). (R1.5)
    pub palette: u8,
    /// VDP priority bit (0 = low, 1 = high) — the sprite's depth vs the
    /// background planes. Lets a metasprite split into front/back HD layers
    /// (addendum §1). MSB of the sprite attribute word.
    pub priority: u8,
    /// SAT slot index (0–79) of this occurrence. Lets Ayther suppress a specific
    /// sprite in the render (hide-by-hash) without re-deriving the chain.
    pub slot: u8,
    /// VDP horizontal-flip bit used to mirror the HD asset automatically.
    pub hflip: u8,
    /// VDP vertical flip bit (CU-AN-11).
    pub vflip: u8,
}

/// Computes the stable in-between identity of an ordered pose-member list.
pub fn pose_key_of(hashes: &[u64]) -> u64 {
    let mut b = Vec::with_capacity(hashes.len() * 8);
    for h in hashes {
        b.extend_from_slice(&h.to_le_bytes());
    }
    xxh3_64(&b)
}

/// Computes the in-between identity of a pose including its relative member flips.
///
/// `flips` is parallel to `hashes` (bit 0 = H, bit 1 = V). Only the flip of each
/// member RELATIVE to member 0 counts: mirroring the whole pose, or inverting
/// every member at once, is a state of the same pose. Absent flips, a length
/// that does not match `hashes`, a single member, or uniform flips return
/// [`pose_key_of`] unchanged, so only poses with mixed flips get a new key.
/// Otherwise it is xxHash3 over the member hashes in captured order followed by
/// one byte `(f_i ^ f_0) & 3` per member.
pub fn pose_key_with_flips(hashes: &[u64], flips: Option<&[u8]>) -> u64 {
    let Some(fl) = flips.filter(|f| f.len() == hashes.len() && hashes.len() >= 2) else {
        return pose_key_of(hashes);
    };
    let f0 = fl[0];
    if fl.iter().all(|&f| (f ^ f0) & 3 == 0) {
        return pose_key_of(hashes);
    }
    let mut b = Vec::with_capacity(hashes.len() * 9);
    for h in hashes {
        b.extend_from_slice(&h.to_le_bytes());
    }
    b.extend(fl.iter().map(|&f| (f ^ f0) & 3));
    xxh3_64(&b)
}

/// One resolved HD substitution for a sprite.
#[derive(Clone, Debug)]
pub struct SpriteSub {
    /// Logical HD asset path inside the pack.
    pub asset_path: String,
    /// Horizontal top-left position in screen pixels.
    pub screen_x: i16,
    /// Vertical top-left position in screen pixels.
    pub screen_y: i16,
    /// Destination width in native tiles.
    pub w_tiles: u8,
    /// Destination height in native tiles.
    pub h_tiles: u8,
    /// Exact destination width in pixels.
    ///
    /// Pose bounding boxes need not be tile-aligned. Zero derives the width from
    /// [`Self::w_tiles`] for tile-exact producers.
    pub w_px: u16,
    /// Exact destination height in pixels; zero derives it from [`Self::h_tiles`].
    pub h_px: u16,
    /// Pose-match transform: bit 0 is horizontal mirror and bit 1 is vertical
    /// mirror; zero is the captured orientation.
    ///
    /// The renderer applies these bits to the canonical asset. Per-sprite results
    /// and variant-selected poses use zero because orientation is handled by their
    /// own candidate or occurrence data.
    pub mirror: u8,
    /// Palette observed on the sprite or pose anchor, or `0xFF` when unknown.
    ///
    /// Anchoring color modulation to a specific member avoids selecting the
    /// palette of an unrelated overlapping occurrence.
    pub palette: u8,
    /// Stable identity of the pose that emitted this substitution.
    ///
    /// It is xxHash3 over member hashes in captured order; a per-sprite result
    /// hashes its single member, so one-sprite `[[sub]]` and `[[pose]]` entries
    /// share an identity. A pose whose members carry mixed flips also hashes
    /// each member's flip relative to member 0 (see [`pose_key_with_flips`]),
    /// so two poses that differ only in a member's relative flip get distinct
    /// keys. [`TweenPlayer`] uses the value to track instances and ignore
    /// variant changes that do not represent a new pose.
    pub pose_key: u64,
    /// Authored palette of the chosen candidate when it differs from the observed
    /// palette, or `0xFF` when no palette synthesis is required.
    pub synth_pal: u8,
    /// Authored E1 tint reference: average 0–255 RGB of the CRAM line captured
    /// with the pose. `[0, 0, 0]` selects the scalar peak-hold fallback.
    pub ref_rgb: [u8; 3],
    /// Horizontal origin of the normalized asset sub-rectangle.
    pub u0: f32,
    /// Vertical origin of the normalized asset sub-rectangle.
    pub v0: f32,
    /// Width of the normalized asset sub-rectangle.
    pub uw: f32,
    /// Height of the normalized asset sub-rectangle.
    pub vh: f32,
    /// Grayscale costume-tint mask for a pose's base asset.
    ///
    /// White follows the full palette tint and black preserves only luminance.
    /// An empty string means no mask. The mask uses the same UV sub-rectangle as
    /// the asset.
    pub mask_path: String,
    /// Colour zones of the asset (spec 018, DT-2): red, green and blue are
    /// zones 0-2 and what stays black is zone 3. Empty = the whole asset is
    /// zone 3. Same UV sub-rectangle as the asset.
    pub zones_path: String,
    /// Colour adjustment of each zone. All zero = the asset as drawn.
    pub zone: ZoneAdjust,
}

/// Number of colour zones of an asset: three channels plus what stays black.
pub const COLOR_ZONES: usize = 4;

/// Hue, saturation and brightness change of one colour zone (spec 018, DT-3).
/// The renderer applies it while drawing, so several colours share one image.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ColorAdjust {
    /// Hue rotation in degrees, -180 to 180.
    pub hue: i16,
    /// Saturation change in percent, -100 (grey) to 100 (double).
    pub sat: i8,
    /// Brightness change in percent, -100 (black) to 100 (double).
    pub val: i8,
}

/// The adjustments of the four zones of an asset.
pub type ZoneAdjust = [ColorAdjust; COLOR_ZONES];

impl ColorAdjust {
    /// The adjustment with its values inside their ranges.
    pub fn clamped(hue: i32, sat: i32, val: i32) -> Self {
        ColorAdjust {
            hue: hue.clamp(-180, 180) as i16,
            sat: sat.clamp(-100, 100) as i8,
            val: val.clamp(-100, 100) as i8,
        }
    }

    /// Parses `"h,s,v"`; anything else changes nothing.
    fn parse(v: &str) -> Self {
        let n: Vec<i32> = v
            .split(',')
            .filter_map(|x| x.trim().parse::<i32>().ok())
            .collect();
        match n[..] {
            [h, s, b] => Self::clamped(h, s, b),
            _ => Self::default(),
        }
    }
}

// ---------------------------------------------------------------------------
// SpriteHasher
// ---------------------------------------------------------------------------

/// Extracts and catalogs sprite identities from VDP sprite-table data.
pub struct SpriteHasher {
    /// Total unique sprites accumulated across frames.
    catalog: HashMap<u64, (u64, u8, u8)>, // hash → (first_frame, w, h)
    frame_index: u64,
    last_occurrences: Vec<SpriteOccurrence>,
    /// Detects animation cycles from SAT slot histories.
    anim_grouper: AnimationGrouper,
}

impl SpriteHasher {
    /// Creates an empty sprite catalog and animation grouper.
    pub fn new() -> Self {
        Self {
            catalog: HashMap::new(),
            frame_index: 0,
            last_occurrences: Vec::new(),
            anim_grouper: AnimationGrouper::new(),
        }
    }

    /// Process one frame of VRAM data.
    ///
    /// Parses the SAT starting at `sat_base` (default: `SAT_BASE_H40`).
    /// Returns the number of *new* unique sprites discovered this frame.
    pub fn process_vram(&mut self, vram: &[u8], sat_base: usize) -> u32 {
        self.last_occurrences.clear();

        // Resolve the SAT base. SAT_AUTODETECT recovers it from VRAM structure
        // (the production path); an explicit value is used as-is (unit tests).
        let sat_base = if sat_base == SAT_AUTODETECT {
            match Self::detect_sat_base(vram) {
                Some(b) => b,
                None => return 0, // no plausible SAT this frame → no sprites
            }
        } else {
            sat_base
        };

        if vram.len() < sat_base + MAX_SPRITES_H40 * SAT_ENTRY_SIZE {
            return 0;
        }

        let mut new_this_frame = 0u32;

        // Escaneo LINEAL de los 80 slots — NO seguir la cadena de links. La lista
        // autoritativa de Y/size/link vive en el cache interno de SAT del VDP
        // (actualizado al ESCRIBIR la SAT); la copia en VRAM puede quedar stale:
        // Sonic 2 EHZ deja una cadena CÍCLICA (17→68→49→17…) que atrapa a un
        // chain-walk en 3 sprites y nunca llega al jugador (validado contra ROM
        // en tools/mode3_spike). Los slots no usados quedan parqueados fuera de
        // pantalla (Y crudo = 0 → screen −128) → el filtro de abajo los descarta.
        for slot in 0..MAX_SPRITES_H40 {
            let entry_off = sat_base + slot * SAT_ENTRY_SIZE;
            if entry_off + SAT_ENTRY_SIZE > vram.len() {
                break;
            }

            let entry = &vram[entry_off..entry_off + SAT_ENTRY_SIZE];

            // La entrada SAT son 4 WORDS del 68k. El buffer de VRAM del fork viene
            // word-swapped en hosts LE (byte lógico en off^1): leer cada word en
            // LITTLE-ENDIAN reconstruye el word big-endian del bus — la MISMA
            // convención que los lectores de nametables (ayther_session rd16) y
            // el escaneo SAT de tools/mode3_spike (vrd16), validada contra ROM.
            let rdw = |o: usize| -> u16 { (entry[o] as u16) | ((entry[o + 1] as u16) << 8) };
            let w0 = rdw(0); // Y (bits 9:0)
            let w1 = rdw(2); // width (11:10) · height (9:8) · link (6:0)
            let w2 = rdw(4); // pri (15) · pal (14:13) · vflip (12) · hflip (11) · tile (10:0)
            let w3 = rdw(6); // X (bits 8:0)

            let screen_y = (w0 & 0x3FF) as i16 - SPRITE_COORD_OFFSET;
            let w = (((w1 >> 10) & 0x3) as u8) + 1; // ancho en tiles (1..4)
            let h = (((w1 >> 8) & 0x3) as u8) + 1; // alto en tiles (1..4)
            let priority = ((w2 >> 15) & 0x1) as u8;
            let palette = ((w2 >> 13) & 0x3) as u8;
            let vflip = (w2 & 0x1000) != 0;
            let hflip = (w2 & 0x0800) != 0;
            let tile_idx = w2 & 0x7FF;
            let screen_x = (w3 & 0x1FF) as i16 - SPRITE_COORD_OFFSET;

            // Saltar sprites fuera de pantalla (ver offscreen_discarded: parqueados/
            // escondidos o stale más allá del borde — predicado compartido con el
            // matching de poses).
            if offscreen_discarded(screen_x, screen_y, w, h) {
                continue;
            }

            // Compute the hash of the sprite's tile pattern data from VRAM.
            let hash = self.hash_sprite_pattern(vram, tile_idx as usize, w, h);

            // Record to animation grouper (uses current group cache — updated every
            // ANIM_RECOMPUTE_PERIOD frames by advance_frame below).
            self.anim_grouper.record(slot as u8, hash);
            let anim_group_id = self.anim_grouper.group_id_for(hash);

            // Record occurrence.
            self.last_occurrences.push(SpriteOccurrence {
                hash,
                anim_group_id,
                w_tiles: w,
                h_tiles: h,
                screen_x,
                screen_y,
                link: (w1 & 0x7F) as u8,
                palette,
                priority,
                slot: slot as u8,
                hflip: hflip as u8,
                vflip: vflip as u8,
            });

            use std::collections::hash_map::Entry;
            if let Entry::Vacant(e) = self.catalog.entry(hash) {
                e.insert((self.frame_index, w, h));
                new_this_frame += 1;
            }
        }

        // Advance the grouper frame counter; may trigger a group recompute.
        self.anim_grouper.advance_frame();
        self.frame_index += 1;
        new_this_frame
    }

    /// Process the list of sprites the VDP actually PARSED this frame, captured by
    /// the fork in `parse_satb` (id 0x10B). Records are 10 bytes:
    /// `{yr: u16, xr: u16, attr: u16, w: u8, h: u8,
    /// sat_idx: u8, chain_pos: u8}`. `sat_idx` is the actual SAT entry index used
    /// by the suppression mask, not the record-list position. `chain_pos` is the
    /// VDP link-chain draw priority, with smaller values in front. This is the
    /// authoritative "what was drawn" source and is robust to a SAT rewritten or
    /// rebased mid-frame. Tiles are hashed from `vram`. Empty `data` returns 0.
    pub fn process_parsed_sprites(&mut self, data: &[u8], vram: &[u8]) -> u32 {
        self.last_occurrences.clear();
        let mut new_this_frame = 0u32;
        let n = data.len() / 10;
        // Spec 002 (R5, RF-9.1): the same SAT entry parsed twice — the same
        // first 9 bytes: position, attributes, size and slot — is one sprite.
        // It keeps its first occurrence, at the frontmost chain position.
        let mut seen: Vec<(&[u8], usize)> = Vec::with_capacity(n);
        for i in 0..n {
            let o = i * 10;
            let key = &data[o..o + 9];
            if let Some(&(_, at)) = seen.iter().find(|(k, _)| *k == key) {
                let link = &mut self.last_occurrences[at].link;
                *link = (*link).min(data[o + 9]);
                continue;
            }
            let yr = (u16::from_le_bytes([data[o], data[o + 1]]) & 0x1FF) as i16;
            let xr = (u16::from_le_bytes([data[o + 2], data[o + 3]]) & 0x1FF) as i16;
            let attr = u16::from_le_bytes([data[o + 4], data[o + 5]]);
            let w = data[o + 6].max(1);
            let h = data[o + 7].max(1);
            let sat_idx = data[o + 8];
            let chain_pos = data[o + 9];
            let screen_x = xr - SPRITE_COORD_OFFSET;
            let screen_y = yr - SPRITE_COORD_OFFSET;
            if offscreen_discarded(screen_x, screen_y, w, h) {
                continue;
            }
            let tile_idx = (attr & 0x07FF) as usize;
            if tile_idx == 0 {
                continue;
            } // sprite vacío
            let hflip = (attr & 0x0800) != 0;
            let vflip = (attr & 0x1000) != 0;
            let palette = ((attr >> 13) & 0x3) as u8;
            let priority = ((attr >> 15) & 0x1) as u8;

            let hash = self.hash_sprite_pattern(vram, tile_idx, w, h);
            self.anim_grouper.record(sat_idx, hash); // por slot SAT real (identidad estable)
            let anim_group_id = self.anim_grouper.group_id_for(hash);
            self.last_occurrences.push(SpriteOccurrence {
                hash,
                anim_group_id,
                w_tiles: w,
                h_tiles: h,
                screen_x,
                screen_y,
                link: chain_pos, // prioridad real de dibujo del VDP (C1)
                palette,
                priority,
                slot: sat_idx, // índice SAT real → supresión 0x103 alineada
                hflip: hflip as u8,
                vflip: vflip as u8,
            });
            seen.push((key, self.last_occurrences.len() - 1));
            use std::collections::hash_map::Entry;
            if let Entry::Vacant(e) = self.catalog.entry(hash) {
                e.insert((self.frame_index, w, h));
                new_this_frame += 1;
            }
        }
        self.anim_grouper.advance_frame();
        self.frame_index += 1;
        new_this_frame
    }

    /// Returns the cumulative number of unique sprite patterns.
    pub fn unique_sprite_count(&self) -> u32 {
        self.catalog.len() as u32
    }
    /// Returns sprite occurrences from the most recently processed frame.
    pub fn last_occurrences(&self) -> &[SpriteOccurrence] {
        &self.last_occurrences
    }

    /// Detected animation clips (C-S1): the ordered pose sequence + per-frame
    /// duration + looping for each animation group, derived from the SAT slot
    /// histories. Stable order (sorted by id). Empty until the grouper has warmed
    /// up (ANIM_RECOMPUTE_PERIOD frames). The artist refines these in the
    /// animation workspace, where artists can refine the detected result.
    pub fn animation_clips(&self) -> &[AnimationClip] {
        self.anim_grouper.clips()
    }

    /// Reset the animation detector (clear all slot history / groups / clips).
    /// Called at the start of clip generation (C-S5) so the detected clips reflect
    /// only the recording being scanned, not whatever played before.
    pub fn reset_animation_grouper(&mut self) {
        self.anim_grouper.reset();
    }

    const GROUPER_STATE_MAGIC: &'static [u8; 8] = b"AYAGRPS\0";
    const GROUPER_STATE_VERSION: u16 = 1;

    /// Serializes the animation grouper and the hasher's frame counter: the
    /// state that decides each occurrence's `anim_group_id` in later frames
    /// (spec 002, contracts.md C4 `animation_grouper`). The catalog of unique
    /// sprites only feeds a diagnostic count and is not included.
    pub fn save_animation_grouper_state(&self) -> Vec<u8> {
        let mut w = StateWriter::new(Self::GROUPER_STATE_MAGIC, Self::GROUPER_STATE_VERSION);
        w.u64(self.frame_index);
        self.anim_grouper.save(&mut w);
        w.finish()
    }

    fn parse_animation_grouper_state(payload: &[u8]) -> Option<(u64, AnimationGrouper)> {
        let mut r = StateReader::open(
            payload,
            Self::GROUPER_STATE_MAGIC,
            Self::GROUPER_STATE_VERSION,
        )?;
        let frame_index = r.u64()?;
        let grouper = AnimationGrouper::parse(&mut r)?;
        r.finish()?;
        Some((frame_index, grouper))
    }

    /// Whether `payload` is a complete grouper state this version can restore.
    pub fn validate_animation_grouper_state(payload: &[u8]) -> bool {
        Self::parse_animation_grouper_state(payload).is_some()
    }

    /// Replaces the grouper state only when the whole payload is valid.
    pub fn restore_animation_grouper_state(&mut self, payload: &[u8]) -> bool {
        match Self::parse_animation_grouper_state(payload) {
            Some((frame_index, grouper)) => {
                self.frame_index = frame_index;
                self.anim_grouper = grouper;
                true
            }
            None => false,
        }
    }

    /// Recover the SAT base address from VRAM contents.
    ///
    /// The hardware processes sprites by following the SAT *link chain* from
    /// entry 0, so a real SAT has a coherent chain (acyclic, in-range links,
    /// terminating at link 0) whose sprites sit on the visible screen. Random
    /// VRAM tile data almost never forms such a chain. We score every
    /// 512-byte-aligned candidate base (the MD SAT alignment) and return the
    /// best one, or `None` if no plausible SAT is present this frame.
    ///
    /// Pure function of `vram` — deterministic, holds no cross-frame state, so it
    /// is safe for the savestate-determinism guarantees.
    pub fn detect_sat_base(vram: &[u8]) -> Option<usize> {
        const ALIGN: usize = 0x200; // MD SAT is 512-byte aligned (1 KB in H40)
        let mut best: Option<(usize, u32)> = None;
        let mut base = 0usize;
        while base + MAX_SPRITES_H40 * SAT_ENTRY_SIZE <= vram.len() {
            if let Some(score) = Self::sat_chain_score(vram, base) {
                // Strictly-greater keeps the lowest-addressed base on ties →
                // deterministic regardless of scan order.
                if best.is_none_or(|(_, b)| score > b) {
                    best = Some((base, score));
                }
            }
            base += ALIGN;
        }
        best.map(|(b, _)| b)
    }

    /// Score a candidate SAT base by walking the link chain from entry 0.
    /// Returns `Some(score)` for a coherent chain (score favours more on-screen
    /// sprites, then a longer chain), or `None` if the chain is implausible
    /// (out-of-range link, or too few on-screen sprites).
    ///
    /// The caller guarantees `base + MAX_SPRITES_H40 * SAT_ENTRY_SIZE <= len`, so
    /// any slot index in `0..MAX_SPRITES_H40` is in bounds.
    fn sat_chain_score(vram: &[u8], base: usize) -> Option<u32> {
        const MIN_HOPS: u32 = 3;
        const MIN_ONSCREEN: u32 = 3;

        let mut seen = [false; MAX_SPRITES_H40];
        let mut next = 0usize;
        let mut hops = 0u32;
        let mut on_screen = 0u32;

        loop {
            if seen[next] {
                break;
            } // cycle → stop walking
            seen[next] = true;

            let off = base + next * SAT_ENTRY_SIZE;
            let e = &vram[off..off + SAT_ENTRY_SIZE];

            // Words LE del buffer del fork (ver process_vram): reconstruyen los
            // words big-endian del 68k.
            let rdw = |o: usize| -> u16 { (e[o] as u16) | ((e[o + 1] as u16) << 8) };
            let w1 = rdw(2); // width (11:10) · height (9:8) · link (6:0)

            let screen_y = (rdw(0) & 0x3FF) as i16 - SPRITE_COORD_OFFSET;
            let screen_x = (rdw(6) & 0x1FF) as i16 - SPRITE_COORD_OFFSET;
            let w = (((w1 >> 10) & 0x3) as i16 + 1) * 8;
            let h = (((w1 >> 8) & 0x3) as i16 + 1) * 8;

            // On a 320×224 (H40) frame with one tile of slack — covers H32 too.
            if screen_x > -w && screen_x < 336 && screen_y > -h && screen_y < 240 {
                on_screen += 1;
            }
            hops += 1;

            let link = (w1 & 0x7F) as usize;
            if link == 0 {
                break;
            } // normal end of chain
            if link >= MAX_SPRITES_H40 {
                return None;
            } // OOR link → not a SAT
            next = link;
        }

        (hops >= MIN_HOPS && on_screen >= MIN_ONSCREEN).then_some(on_screen * 1000 + hops.min(999))
    }

    // ---- private ----

    /// Hash all tile data for a sprite pattern, normalised for flips.
    /// Hash del PATRÓN CRUDO del sprite en VRAM — flip-INVARIANTE por
    /// construcción: una instancia espejada por el VDP usa los MISMOS tiles, así
    /// que comparte hash con la cara original. La identidad de pose, los
    /// arreglos espejados del matching y las variantes por flip DEPENDEN de esta
    /// propiedad; la versión anterior aplicaba hflip/vflip al decodificar (hash
    /// de la apariencia) y un espejo hasheaba distinto → «Walk 01» y «Walk 05»
    /// de Golden Axe se creaban como poses distintas. La orientación observada
    /// viaja aparte en la occurrence (hflip/vflip). Paleta-ciego: se hashea el
    /// índice de color 0-15, no el color. Para occurrences SIN flip el buffer es
    /// byte-idéntico al de la versión anterior → esos hashes no migran.
    fn hash_sprite_pattern(&self, vram: &[u8], tile_idx: usize, w: u8, h: u8) -> u64 {
        let total_tiles = w as usize * h as usize;
        let mut luma_buf = Vec::with_capacity(total_tiles * 64);

        // Tiles del sprite: contiguos en VRAM (column-major del SAT = orden de
        // almacenamiento). Se recorren en ese orden, sin transformar.
        for t in 0..total_tiles {
            let tile_off = (tile_idx + t) * VRAM_TILE_BYTES;
            if tile_off + VRAM_TILE_BYTES > vram.len() {
                luma_buf.extend_from_slice(&[0u8; 64]);
                continue;
            }
            // Decode 4bpp: each byte = 2 pixels (high nibble first).
            // Quantise palette index directly (0-15 → 4-bit value, palette-blind).
            for &byte in &vram[tile_off..tile_off + VRAM_TILE_BYTES] {
                luma_buf.push((byte >> 4) & 0x0F);
                luma_buf.push(byte & 0x0F);
            }
        }

        xxh3_64(&luma_buf)
    }
}

impl Default for SpriteHasher {
    fn default() -> Self {
        Self::new()
    }
}

// ---------------------------------------------------------------------------
// SpriteSubstitutor
// ---------------------------------------------------------------------------

/// Maps a sprite identity → HD asset path.
///
/// The `hash` is flip- and palette-blind by design, so a bare hash is the most
/// general key (rule 4 in `lookup_in` = the historical behaviour). A `[[sub]]`
/// in the pack TOML may additionally pin `palette` and/or `flip`; `resolve` then
/// picks the **most specific** match, letting one pattern carry different HD art
/// per palette (day/night, P1/P2) or per direction (hand-mirrored, not the
/// automatic flip) — the "variantes" of the authoring model.
///
/// Priority model (unchanged): overrides (Lua) > catalog (pack TOML).
/// Per-sprite catalog entry with its authored color reference.
#[derive(Clone, Debug, PartialEq)]
pub struct SubDef {
    /// Logical HD asset path.
    pub asset: String,
    /// Authored reference color; zero selects legacy scalar tinting.
    pub ref_rgb: [u8; 3],
}

/// Resolves individual sprite hashes to HD assets.
pub struct SpriteSubstitutor {
    catalog: HashMap<u64, SubDef>, // hash → def (comodín: cualquier paleta)
    pal_catalog: HashMap<(u64, u8), SubDef>, // (hash, paleta) → def (variante por paleta, CU-AN-10)
    overrides: HashMap<u64, SubDef>,
}

impl SpriteSubstitutor {
    /// Creates an empty sprite substitution catalog.
    pub fn new() -> Self {
        Self {
            catalog: HashMap::new(),
            pal_catalog: HashMap::new(),
            overrides: HashMap::new(),
        }
    }

    /// The textures the per-sprite catalog can draw (spec 002, R6, BR-091):
    /// each asset once, sorted, so the list does not depend on map order.
    pub fn catalog_assets(&self) -> Vec<String> {
        let mut out: Vec<String> = self
            .catalog
            .values()
            .chain(self.pal_catalog.values())
            .map(|d| d.asset.clone())
            .filter(|a| !a.is_empty())
            .collect();
        out.sort();
        out.dedup();
        out
    }

    /// Load from `sprite_substitutions.toml` in the pack.
    pub fn load_from_pack(&mut self, pack: &crate::archive_vfs::AyArchive) {
        self.catalog.clear();
        self.pal_catalog.clear();
        if let Some(data) = pack.read("sprite_substitutions.toml")
            && let Ok(s) = std::str::from_utf8(&data)
        {
            self.parse_toml(s);
        }
    }

    /// Returns the total number of wildcard and palette-specific catalog entries.
    pub fn catalog_len(&self) -> usize {
        self.catalog.len() + self.pal_catalog.len()
    }

    /// Live authoring override (Lua / Lab). Hash-only = wildcard on palette and
    /// orientation (rule 4), preserving the historical hash-keyed behaviour.
    /// An absent color reference selects the legacy scalar-tint path.
    pub fn add_override(&mut self, hash: u64, asset_path: String) {
        self.add_override_ref(hash, asset_path, [0, 0, 0]);
    }
    /// Registers a live override with an authored reference color.
    pub fn add_override_ref(&mut self, hash: u64, asset_path: String, ref_rgb: [u8; 3]) {
        self.overrides.insert(
            hash,
            SubDef {
                asset: asset_path,
                ref_rgb,
            },
        );
    }
    /// Removes all live per-sprite overrides.
    pub fn clear_overrides(&mut self) {
        self.overrides.clear();
    }
    /// Returns the number of live per-sprite overrides.
    pub fn override_len(&self) -> usize {
        self.overrides.len()
    }

    /// Resolves sprite occurrences to HD substitution instructions.
    ///
    /// Priority is live override, then palette-specific `(hash, palette)`, then
    /// wildcard `hash`.
    pub fn resolve(&self, occurrences: &[SpriteOccurrence]) -> Vec<SpriteSub> {
        occurrences
            .iter()
            .filter_map(|occ| {
                let def = self
                    .overrides
                    .get(&occ.hash)
                    .or_else(|| self.pal_catalog.get(&(occ.hash, occ.palette)))
                    .or_else(|| self.catalog.get(&occ.hash))?;
                Some(SpriteSub {
                    asset_path: def.asset.clone(),
                    screen_x: occ.screen_x,
                    screen_y: occ.screen_y,
                    w_tiles: occ.w_tiles,
                    h_tiles: occ.h_tiles,
                    w_px: occ.w_tiles as u16 * 8,
                    h_px: occ.h_tiles as u16 * 8,
                    mirror: 0, // per-sprite: el flip lo deriva el motor de la occ
                    palette: occ.palette,
                    pose_key: pose_key_of(&[occ.hash]),
                    synth_pal: 0xFF,      // per-sprite: sin síntesis de paleta
                    ref_rgb: def.ref_rgb, //  ref autorada; [0,0,0] → peak-hold
                    u0: 0.0,
                    v0: 0.0,
                    uw: 1.0,
                    vh: 1.0,
                    mask_path: String::new(), // per-sprite: sin Vestuario
                    zones_path: String::new(),
                    zone: ZoneAdjust::default(),
                })
            })
            .collect()
    }

    fn parse_toml(&mut self, s: &str) {
        #[derive(serde::Deserialize)]
        struct SubEntry {
            hash: String,
            asset: String,
            palette: Option<u8>,
            //  referencia cromática E1 "r,g,b" (mismo dialecto que [[pose]] ref).
            #[serde(rename = "ref")]
            ref_rgb: Option<String>,
        }
        #[derive(serde::Deserialize)]
        struct SubFile {
            #[serde(rename = "sub")]
            subs: Option<Vec<SubEntry>>,
        }

        if let Ok(file) = toml::from_str::<SubFile>(s) {
            for entry in file.subs.unwrap_or_default() {
                let hex = entry
                    .hash
                    .trim()
                    .trim_start_matches("0x")
                    .trim_start_matches("0X");
                if let Ok(hash) = u64::from_str_radix(hex, 16) {
                    let ref_rgb = entry
                        .ref_rgb
                        .as_deref()
                        .map(|r| {
                            let mut it = r.split(',').map(|x| x.trim().parse::<u8>().unwrap_or(0));
                            let mut out = [0u8; 3];
                            for c in &mut out {
                                *c = it.next().unwrap_or(0);
                            }
                            out
                        })
                        .unwrap_or([0, 0, 0]);
                    let def = SubDef {
                        asset: entry.asset,
                        ref_rgb,
                    };
                    match entry.palette {
                        // `palette = N` → variante por paleta (CU-AN-10). Sin el campo →
                        // comodín (cualquier paleta), el comportamiento histórico.
                        Some(p) => {
                            self.pal_catalog.insert((hash, p & 0x3), def);
                        }
                        None => {
                            self.catalog.insert(hash, def);
                        }
                    }
                }
            }
        }
    }
}

impl Default for SpriteSubstitutor {
    fn default() -> Self {
        Self::new()
    }
}

// ---------------------------------------------------------------------------
// PoseSetSubstitutor (CU-AN multi-sprite) — sustitución por FIRMA DE POSE. Una
// pose multi-sprite ANIMADA = un conjunto de hashes que sólo está presente en SU
// frame; cuando todos sus hashes aparecen (sin reclamar), se sustituye por UN HD en
// el bbox de los miembros y se reclaman (claim) para que el per-sprite no los
// re-sustituya. Distinto del metasprite (matchea por anim_group_id, ESTABLE entre
// frames → estático): acá la clave es el SET de hashes → anima por frame.
// ---------------------------------------------------------------------------
/// Authored variant key for a pose asset candidate.
///
/// A value of `-1` makes a palette or flip axis a wildcard. `slots` and `sig`
/// optionally identify stable palette content rather than only its line index.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VariantKey {
    /// Palette line, or `-1` for any line.
    pub palette: i8,
    /// Horizontal-flip requirement, or `-1` for either state.
    pub hflip: i8,
    /// Vertical-flip requirement, or `-1` for either state.
    pub vflip: i8,
    /// Palette-slot mask used by the content signature.
    pub slots: u16,
    /// Stable palette-content signature; zero disables this axis.
    pub sig: u64,
}

impl Default for VariantKey {
    fn default() -> Self {
        VariantKey {
            palette: -1,
            hflip: -1,
            vflip: -1,
            slots: 0,
            sig: 0,
        }
    }
}

/// Computes a stable content signature for selected slots in one palette line.
///
/// The signature is xxHash3 over raw 9-bit R0–2/G3–5/B6–8 colors in slot order.
/// Callers provide a latched stable line so fades preserve identity. Authoring and
/// runtime use the same function to prevent signature drift.
pub fn palette_signature(cram_words: &[u16], line: u8, slots: u16) -> u64 {
    let mut buf = [0u8; 32];
    let mut n = 0usize;
    for s in 0..16usize {
        if slots & (1 << s) == 0 {
            continue;
        }
        let c = cram_words
            .get((line as usize & 3) * 16 + s)
            .copied()
            .unwrap_or(0)
            & 0x01FF;
        buf[n] = (c & 0xFF) as u8;
        buf[n + 1] = (c >> 8) as u8;
        n += 2;
    }
    xxh3_64(&buf[..n])
}

/// Relationship between a candidate signature and latched live palette content.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SigState {
    /// Candidate has no content signature.
    None,
    /// Candidate signature matches the latched palette.
    Match,
    /// Candidate signature conflicts with the latched palette.
    Mismatch,
    /// The palette has not remained stable long enough to compare.
    Unknown,
}

/// Result of selecting the closest authored variant.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct VariantResolve {
    /// Selected candidate index, or `-1` to use the default asset.
    pub index: i32, // candidato elegido (-1 = ninguno → default)
    /// Whether every discriminating axis matched exactly.
    pub exact: bool, // cubre el target sin sintetizar nada
    /// Whether the renderer must synthesize a horizontal mirror.
    pub apply_hflip: bool, // sintetizar espejo horizontal
    /// Whether the renderer must synthesize a vertical mirror.
    pub apply_vflip: bool, // sintetizar espejo vertical
    /// Whether the renderer must approximate a palette mismatch by tinting.
    pub palette_synth: bool, // paleta no matcheó → aproximar como tono
}

/// Selects the candidate closest to an observed palette and flip state.
///
/// Exact matches outrank wildcards, which outrank synthesized palette or flip
/// states. Palette differences carry more weight than flip differences, and ties
/// select the lower candidate index. No candidates yields index -1.
pub fn resolve_nearest_variant(t: VariantKey, cands: &[VariantKey]) -> VariantResolve {
    resolve_nearest_variant_sig(t, cands, &[])
}

/// Selects the closest candidate while also considering palette signatures.
///
/// `sigs` is parallel to `cands`; missing entries are treated as
/// [`SigState::None`]. A matching signature outranks palette index and wildcard
/// matches, while a mismatching signature is penalized below ordinary synthesis.
/// When no signatures are supplied, ordering matches [`resolve_nearest_variant`].
pub fn resolve_nearest_variant_sig(
    t: VariantKey,
    cands: &[VariantKey],
    sigs: &[SigState],
) -> VariantResolve {
    let mism = |cv: i8, tv: i8| cv != -1 && tv != -1 && cv != tv;
    let wild = |cv: i8, tv: i8| cv == -1 && tv != -1;
    let mut best = VariantResolve {
        index: -1,
        ..Default::default()
    };
    let mut best_cost = i32::MAX;
    for (i, c) in cands.iter().enumerate() {
        let pal_m = mism(c.palette, t.palette);
        let hf_m = mism(c.hflip, t.hflip);
        let vf_m = mism(c.vflip, t.vflip);
        let sig = sigs.get(i).copied().unwrap_or(SigState::None);
        let cost = if pal_m {
            200
        } else if wild(c.palette, t.palette) {
            20
        } else {
            0
        } + if hf_m {
            2
        } else if wild(c.hflip, t.hflip) {
            1
        } else {
            0
        } + if vf_m {
            2
        } else if wild(c.vflip, t.vflip) {
            1
        } else {
            0
        } + match sig {
            SigState::Match => 0,
            SigState::Mismatch => 400,
            SigState::None | SigState::Unknown => 50,
        };
        if cost < best_cost {
            best_cost = cost;
            best = VariantResolve {
                index: i as i32,
                exact: !pal_m && !hf_m && !vf_m,
                apply_hflip: hf_m,
                apply_vflip: vf_m,
                palette_synth: pal_m,
            };
        }
    }
    best
}

/// An authored look of a pose: when it applies and what it is drawn with.
///
/// It says only what changes; the rest follows the pose (spec 018, RF-10).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct PoseCandidate {
    /// State of the anchor it was authored for.
    pub key: VariantKey,
    /// Replacement asset. Empty = the one of the pose.
    pub asset: String,
    /// Tint mask of its asset. Empty = the one of the pose, if the asset is
    /// also the one of the pose: a mask describes ONE image.
    pub mask: String,
    /// Colour zones of its asset. Empty = inherited like `mask`.
    pub zones: String,
    /// Colour adjustment of each zone.
    pub zone: ZoneAdjust,
    /// E1 tint reference of its own palette (average 0–255 RGB). Its asset is
    /// already drawn in that colour, so the tint is measured against it and not
    /// against the pose. `[0, 0, 0]` = none: the reference of the pose is used.
    pub ref_rgb: [u8; 3],
}

impl From<(VariantKey, String)> for PoseCandidate {
    fn from((key, asset): (VariantKey, String)) -> Self {
        PoseCandidate {
            key,
            asset,
            ..Default::default()
        }
    }
}

/// Parses `"r,g,b"`; what is missing or malformed is 0.
fn parse_rgb(v: &str) -> [u8; 3] {
    let mut it = v.split(',').map(|x| x.trim().parse::<u8>().unwrap_or(0));
    std::array::from_fn(|_| it.next().unwrap_or(0))
}

struct PoseEntry {
    hashes: Vec<u64>,
    /// Offsets relativos de cada miembro respecto del origen de la pose (paralelo a
    /// `hashes`). Some = pose INSTANCIADA: sólo matchea cuando los miembros aparecen
    /// en ESTAS posiciones relativas exactas (bbox 1:1, sin estirar; si los sprites
    /// derivan — plumas que flotan — no matchea y el original queda intacto).
    /// None = legacy por set de hashes (packs viejos).
    rel: Option<Vec<(i16, i16)>>,
    /// Tamaño del bbox de captura en px (0 = desconocido). GUARD del matching legacy:
    /// se rechaza el match si el bbox unión excede ~2× este tamaño → evita el "gigante"
    /// cuando una pose mal mapeada tiene hashes que aparecen DISPERSOS (plumas cayendo).
    max_w: u16,
    max_h: u16,
    /// Asset DEFAULT del elemento (paso 3 de la cascada). Se usa si no hay
    /// candidatos o si ninguno matchea.
    asset: String,
    /// Vestuario: máscara de tinte del asset BASE ("" = sin máscara). Sólo se
    /// adjunta al sub cuando el asset elegido ES el base (los candidatos de
    /// variante son recolor autorado a mano y no la llevan).
    mask: String,
    /// Zonas de color del asset BASE (spec 018, DT-2). "" = sin archivo.
    zones: String,
    /// Posición del `[[pose]]` en el pack, desde 1 (0 = override en vivo). Con
    /// ella el matcher v2 pide el aspecto de SU pose (`pack_look`).
    pack_pos: u32,
    /// Override en vivo que reconoce otro matcher (el v2): acá no compite, sólo
    /// dice su aspecto (`override_look`).
    recognized_apart: bool,
    /// Candidatos por variante: (clave, asset). Vacío = sólo el
    /// default (comportamiento previo). Al matchear, se elige el más próximo a la
    /// variante OBSERVADA del ancla (paleta se matchea, flip se sintetiza).
    candidates: Vec<PoseCandidate>,
    /// Tamaño (w,h) en PX de cada miembro, paralelo a `hashes` (None = pose sin
    /// dims, pre-2026-07). La tolerancia off-screen de un miembro AUSENTE necesita
    /// SUS dims reales: adivinarlas con las del primer miembro visible juzgaba
    /// "parcialmente visible" a una cabeza 8×8 ya totalmente fuera de pantalla →
    /// el match caía en los bordes y el bbox del sub se engordaba mal.
    dims: Option<Vec<(i16, i16)>>,
    /// Cara en que está dibujado el ASSET respecto de la capturada (bit0 = espejo
    /// H · bit1 = V). El flip de presentación de Posar espeja el máster exportado
    /// → el HD se autora en ESA cara; el sub debe XORearlo al espejo del arreglo
    /// detectado o la dirección sale invertida (Run 02 de Tyris).
    base_mirror: u8,
    /// Referencia AUTORADA del tinte E1 (promedio RGB 0-255 de la línea CRAM de
    /// la pose al capturarla). [0,0,0] = sin referencia (poses pre-migración).
    ref_rgb: [u8; 3],
    ///  referencia E1 POR LÍNEA de paleta (0-3) para poses de paletas
    /// MIXTAS — cada quad de grupo tinta contra la ref de SU línea. [0,0,0] =
    /// línea sin ref (el grupo del ancla cae a `ref_rgb`; los demás, al
    /// peak-hold escalar de su línea).
    ref_line: [[u8; 3]; 4],
    ///  flips SAT observados por miembro al CAPTURAR (bit0 = hflip ·
    /// bit1 = vflip, paralelo a `hashes`). Desempata instancias PARCIALES
    /// geométricamente equivalentes en fase 2 por AGREEMENT
    /// (occ.flip == member_flip ^ arr_bits). None = pose legacy sin flips ->
    /// comportamiento previo (orden estable).
    flips: Option<Vec<u8>>,
    /// Identidad del sub (`pose_key_with_flips(hashes, flips)`), calculada una
    /// vez al cargar: dos poses que sólo difieren en el flip RELATIVO de un
    /// miembro son poses distintas y el tween entre ellas se dispara. Poses no
    /// mixtas → `pose_key_of(hashes)`, idéntica a la de siempre.
    pose_key: u64,
}

/// Estado observado de una pose en pantalla: lo que decide su variante.
#[derive(Clone, Copy, Debug)]
pub struct PoseState {
    /// Palette line of the anchor member.
    pub palette: u8,
    /// Horizontal flip of the anchor member.
    pub hflip: u8,
    /// Vertical flip of the anchor member.
    pub vflip: u8,
    /// Mirror of the whole arrangement relative to the capture (bit 0 H,
    /// bit 1 V).
    pub face: u8,
}

/// What a pose is drawn with in an observed state (spec 018, DT-4): the one
/// answer both matchers and the Lab preview use.
///
/// Elección de asset por variante + síntesis pendiente. Además del
/// asset, reporta lo que el sub debe SINTETIZAR porque el candidato no cubre
/// la variante observada: `synth_pal` = paleta AUTORADA del candidato elegido
/// cuando difiere de la observada (el motor aproxima el color como TONO desde
/// la CRAM viva; 0xFF = sin síntesis de paleta) y `synth_mirror` = espejos a
/// aplicar (bit0 H · bit1 V). Antes estos flags se DESCARTABAN acá y la
/// síntesis nunca ocurría.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VariantChoice {
    /// Asset to draw.
    pub asset: String,
    /// Tint mask of that asset, or empty.
    pub mask: String,
    /// Colour zones of that asset, or empty.
    pub zones: String,
    /// Colour adjustment of each zone.
    pub zone: ZoneAdjust,
    /// Authored palette to approximate by tinting, or `0xFF`.
    pub synth_pal: u8,
    /// Mirror to draw the asset with (bit 0 H, bit 1 V).
    pub synth_mirror: u8,
    /// Referencia de tinte de la paleta del candidato ([0,0,0] = la de la pose).
    pub ref_rgb: [u8; 3],
}

/// Lo que `c` hereda de la pose (RF-10): asset, máscara y zonas. La máscara y
/// las zonas describen UNA imagen: las de la base no acompañan a otra.
fn inherited<'a>(pose: &'a PoseEntry, c: &'a PoseCandidate) -> (&'a str, &'a str, &'a str) {
    let asset = if c.asset.is_empty() {
        &pose.asset
    } else {
        &c.asset
    };
    let same = *asset == pose.asset;
    let pick = |own: &'a String, base: &'a String| -> &'a str {
        if !own.is_empty() {
            own
        } else if same {
            base
        } else {
            ""
        }
    };
    (
        asset,
        pick(&c.mask, &pose.mask),
        pick(&c.zones, &pose.zones),
    )
}

/// Asset a usar para una instancia, según la variante observada del ancla. Sin
/// candidatos → el default (sin síntesis). Con candidatos → el más próximo (o
/// el default si ninguno), con sus flags de síntesis. `sig_latch` =
/// firmas de contenido latcheadas por (línea, slots) — el estado de la firma
/// de cada candidato se evalúa contra la línea OBSERVADA del ancla.
fn choose_variant_asset(
    pose: &PoseEntry,
    anchor: PoseState,
    sig_latch: &HashMap<(u8, u16), u64>,
) -> VariantChoice {
    let default = || VariantChoice {
        asset: pose.asset.clone(),
        mask: pose.mask.clone(),
        zones: String::new(), // sin ajustes, las zonas no cambian nada
        zone: ZoneAdjust::default(),
        synth_pal: 0xFF,
        // Sin candidatos, el XOR con base_mirror corrige assets autorados
        // sobre el máster espejado (flip de Posar).
        synth_mirror: (anchor.face ^ pose.base_mirror) & 3,
        ref_rgb: [0; 3],
    };
    if pose.candidates.is_empty() {
        return default();
    }
    let tgt = VariantKey {
        palette: anchor.palette as i8,
        hflip: anchor.hflip as i8,
        vflip: anchor.vflip as i8,
        ..Default::default()
    };
    let keys: Vec<VariantKey> = pose.candidates.iter().map(|c| c.key).collect();
    let sigs: Vec<SigState> = keys
        .iter()
        .map(|k| {
            if k.sig == 0 {
                return SigState::None;
            }
            match sig_latch.get(&(anchor.palette & 3, k.slots)) {
                Some(&live) if live == k.sig => SigState::Match,
                Some(_) => SigState::Mismatch,
                None => SigState::Unknown,
            }
        })
        .collect();
    let r = resolve_nearest_variant_sig(tgt, &keys, &sigs);
    if r.index < 0 {
        return default();
    }
    let chosen = &pose.candidates[r.index as usize];
    let (asset, mask, zones) = inherited(pose, chosen);
    let PoseCandidate {
        key, ref_rgb, zone, ..
    } = chosen;
    // Con referencia propia no hace falta aproximar el tono comparando dos
    // líneas vivas: esa razón, además, no ve los fundidos (las dos se apagan).
    let has_ref = *ref_rgb != [0; 3];
    // Espejos a sintetizar. Ejes EXPLÍCITOS: lo que el resolver no pudo
    // matchear (apply_*). Ejes COMODÍN:
    // el asset está dibujado en la cara BASE de la pose (base_mirror) y "no
    // discrimina" = se presenta en la cara OBSERVADA → sintetizar el XOR que
    // falte. La cara es relativa a la CAPTURA (`face`), como base_mirror: con
    // el flip crudo del ancla, una pose capturada ya espejada por el VDP
    // salía al revés. Sin esto, una instancia espejada que resolvía al base
    // comodín salía con la cara SIN invertir — inconsistente con el
    // auto-espejo por occ del canal per-sprite y con el camino sin candidatos
    // (arr_bits ^ base_mirror).
    // Sin imagen propia se dibuja la de la pose, también en la cara base: que
    // la variante sea de una orientación dice cuándo va, no cómo está dibujada.
    let base_image = chosen.asset.is_empty();
    let mut mirror = 0;
    for (axis, wanted, synth) in [(1, key.hflip, r.apply_hflip), (2, key.vflip, r.apply_vflip)] {
        if base_image || wanted < 0 {
            mirror |= (anchor.face ^ pose.base_mirror) & axis;
        } else if synth {
            mirror |= axis;
        }
    }
    VariantChoice {
        asset: asset.to_string(),
        mask: mask.to_string(),
        zones: if *zone == ZoneAdjust::default() {
            String::new()
        } else {
            zones.to_string()
        },
        zone: *zone,
        synth_pal: if r.palette_synth && key.palette >= 0 && !has_ref {
            key.palette as u8
        } else {
            0xFF
        },
        synth_mirror: mirror,
        ref_rgb: *ref_rgb,
    }
}

/// Owner value for an occurrence that no substitution claimed in a resolve call.
///
/// See [`PoseSetSubstitutor::resolve_with_owners`].
pub const NO_OWNER: u32 = u32::MAX;

/// Resolves whole multi-sprite poses before per-sprite fallback.
pub struct PoseSetSubstitutor {
    catalog: Vec<PoseEntry>,
    /// Overrides EN VIVO (preview de Animar): poses inyectadas desde el Lab sin pack.
    /// Se resuelven ANTES que el catálogo (prioridad) y no se tocan al cargar un pack.
    overrides: Vec<PoseEntry>,
    /// Área VISIBLE del display según el modo de video vivo (H32=256/H40=320 ×
    /// V28=224/V30=240). Límite de la tolerancia off-screen: un miembro ausente se
    /// tolera sólo si su rect esperado queda TOTALMENTE fuera de [0,w)×[0,h) —
    /// las occurrences desaparecen en el borde visible (el VDP no lo dibuja o el
    /// juego lo parquea al salir de cámara), no en la holgura 336/240 del hasher.
    /// El host lo actualiza por frame (ayther_pose_sub_set_screen, im.snap.w/h).
    screen_w: i16,
    screen_h: i16,
    //  identidad por CONTENIDO de paleta. La CRAM viva (64 words
    // empaquetadas) entra por set_cram() cada frame; se trackea la estabilidad
    // POR LÍNEA (≥30 frames sin cambios, criterio ) y las firmas de los
    // (línea, slots) que piden los candidatos se LATCHEAN en estado estable —
    // durante un fade la identidad vigente es la última estable.
    cram: [u16; 64],
    cram_stable: [u32; 4],
    /// Firmas latcheadas: (línea, slots_mask) → xxh3 del último estado estable.
    sig_latch: HashMap<(u8, u16), u64>,
    /// Máscaras de slots que algún candidato con firma usa (qué latchear).
    sig_masks: Vec<u16>,
    /// Lo que el último pack pide y este motor no puede dar (RF-4, RF-24).
    notes: Vec<String>,
}

/// Técnicas de una pose que este motor dibuja (spec 018, RF-3). Un pack con
/// otra avisa y usa lo que traiga del nivel anterior (RF-24).
pub(crate) fn is_known_pose_technique(t: &toml::Value) -> bool {
    t.as_str() == Some("image")
}

///  frames de estabilidad de línea exigidos para computar/latchear firmas.
const SIG_STABLE_FRAMES: u32 = 30;

impl PoseSetSubstitutor {
    /// Creates an empty pose catalog using a 320×240 visible area.
    pub fn new() -> Self {
        Self {
            catalog: Vec::new(),
            overrides: Vec::new(),
            screen_w: 320,
            screen_h: 240,
            cram: [0; 64],
            cram_stable: [0; 4],
            sig_latch: HashMap::new(),
            sig_masks: Vec::new(),
            notes: Vec::new(),
        }
    }

    /// Updates live CRAM and refreshes palette signatures after stable periods.
    ///
    /// Call this before [`Self::resolve`] each frame.
    pub fn set_cram(&mut self, words: &[u16]) {
        if words.len() < 64 {
            return;
        }
        for l in 0..4usize {
            let changed =
                (0..16).any(|s| (words[l * 16 + s] & 0x01FF) != (self.cram[l * 16 + s] & 0x01FF));
            if changed {
                self.cram_stable[l] = 0;
            } else {
                self.cram_stable[l] = self.cram_stable[l].saturating_add(1);
            }
        }
        self.cram[..64].copy_from_slice(&words[..64]);
        for l in 0..4u8 {
            if self.cram_stable[l as usize] < SIG_STABLE_FRAMES {
                continue;
            }
            for &m in &self.sig_masks {
                self.sig_latch
                    .insert((l, m), palette_signature(&self.cram, l, m));
            }
        }
    }

    /// Registra la máscara de slots de un candidato con firma (qué latchear).
    fn note_sig_mask(&mut self, slots: u16) {
        if slots != 0 && !self.sig_masks.contains(&slots) {
            self.sig_masks.push(slots);
        }
    }

    /// Updates the visible native frame dimensions; zero values are ignored.
    pub fn set_screen(&mut self, w: u16, h: u16) {
        if w > 0 && h > 0 {
            self.screen_w = w as i16;
            self.screen_h = h as i16;
        }
    }

    const SIGNATURE_STATE_MAGIC: &'static [u8; 8] = b"AYPSIGS\0";
    const SIGNATURE_STATE_VERSION: u16 = 1;
    /// Latched signatures a restored state may carry: 4 lines × slot masks.
    const SIGNATURE_STATE_LIMIT: usize = 4 * 4096;

    /// Serializes the palette-signature tracking: the last CRAM seen, the
    /// stability counter of each line and the latched signatures, which decide
    /// `SigState` while a palette fades (spec 002, contracts.md C4
    /// `palette_signature`). The slot masks derive from the catalog and are
    /// not included.
    pub fn save_palette_signature_state(&self) -> Vec<u8> {
        let mut w = StateWriter::new(Self::SIGNATURE_STATE_MAGIC, Self::SIGNATURE_STATE_VERSION);
        for word in self.cram {
            w.u16(word);
        }
        for stable in self.cram_stable {
            w.u32(stable);
        }
        let mut latch: Vec<(u8, u16, u64)> = self
            .sig_latch
            .iter()
            .map(|(&(line, slots), &sig)| (line, slots, sig))
            .collect();
        latch.sort_unstable();
        w.count(latch.len());
        for (line, slots, sig) in latch {
            w.u8(line);
            w.u16(slots);
            w.u64(sig);
        }
        w.finish()
    }

    #[allow(clippy::type_complexity)]
    fn parse_palette_signature_state(
        payload: &[u8],
    ) -> Option<([u16; 64], [u32; 4], HashMap<(u8, u16), u64>)> {
        let mut r = StateReader::open(
            payload,
            Self::SIGNATURE_STATE_MAGIC,
            Self::SIGNATURE_STATE_VERSION,
        )?;
        let mut cram = [0u16; 64];
        for word in &mut cram {
            *word = r.u16()?;
        }
        let mut cram_stable = [0u32; 4];
        for stable in &mut cram_stable {
            *stable = r.u32()?;
        }
        let n = r.count(Self::SIGNATURE_STATE_LIMIT)?;
        let mut sig_latch = HashMap::with_capacity(n);
        for _ in 0..n {
            let line = r.u8()?;
            let slots = r.u16()?;
            let sig = r.u64()?;
            if line >= 4 || sig_latch.insert((line, slots), sig).is_some() {
                return None;
            }
        }
        r.finish()?;
        Some((cram, cram_stable, sig_latch))
    }

    /// Whether `payload` is a complete palette-signature state.
    pub fn validate_palette_signature_state(payload: &[u8]) -> bool {
        Self::parse_palette_signature_state(payload).is_some()
    }

    /// Replaces the palette-signature tracking only when the whole payload is
    /// valid.
    pub fn restore_palette_signature_state(&mut self, payload: &[u8]) -> bool {
        match Self::parse_palette_signature_state(payload) {
            Some((cram, cram_stable, sig_latch)) => {
                self.cram = cram;
                self.cram_stable = cram_stable;
                self.sig_latch = sig_latch;
                true
            }
            None => false,
        }
    }

    /// ¿Un sprite de w×h tiles en (x,y) quedaría TOTALMENTE fuera del área
    /// visible? Sólo ahí la ausencia de un miembro es provablemente "salió por
    /// el borde" (uno parcialmente visible se dibuja y genera occurrence).
    fn member_invisible(&self, x: i16, y: i16, w_tiles: u8, h_tiles: u8) -> bool {
        x >= self.screen_w
            || y >= self.screen_h
            || x + (w_tiles as i16) * 8 <= 0
            || y + (h_tiles as i16) * 8 <= 0
    }

    /// Loads pose substitutions from `pose_substitutions.toml` in a pack.
    pub fn load_from_pack(&mut self, pack: &crate::archive_vfs::AyArchive) {
        self.catalog.clear();
        self.notes.clear();
        if let Some(data) = pack.read("pose_substitutions.toml")
            && let Ok(s) = std::str::from_utf8(&data)
        {
            self.parse_toml_in(s, |asset| pack.file_size(asset).is_some());
        }
    }

    /// Parses `pose_substitutions.toml` for a pack whose entries answer
    /// `has_asset` (spec 002, R7, RF-9.3): a pose whose asset is empty or
    /// absent from the pack is not loaded, so it never claims its members and
    /// their originals stay drawn; a variant candidate without its asset is
    /// dropped the same way, and so is one whose colour zones are absent: the
    /// state is then drawn with the base (spec 018, RF-4).
    fn parse_toml_in(&mut self, s: &str, has_asset: impl Fn(&str) -> bool) {
        let valid = |asset: &str| !asset.trim().is_empty() && has_asset(asset);
        let before = self.catalog.len();
        self.parse_toml(s);
        let mut kept = before;
        for i in before..self.catalog.len() {
            if valid(&self.catalog[i].asset) {
                let mut candidates = std::mem::take(&mut self.catalog[i].candidates);
                let pose = &self.catalog[i];
                let notes = &mut self.notes;
                candidates.retain(|c| {
                    let (asset, _, zones) = inherited(pose, c);
                    let lost = if !valid(asset) {
                        asset
                    } else if c.zone != ZoneAdjust::default() && !zones.is_empty() && !valid(zones)
                    {
                        zones
                    } else {
                        return true;
                    };
                    notes.push(format!(
                        "pose {}: a variant needs '{lost}', which is not in the pack; \
                         its state is drawn with the base image",
                        pose.pack_pos
                    ));
                    false
                });
                self.catalog[i].candidates = candidates;
                self.catalog.swap(kept, i);
                kept += 1;
            }
        }
        self.catalog.truncate(kept);
    }

    /// The textures the pose catalog can draw (spec 002, R6, BR-091): each
    /// base and variant asset once, in catalog order — what the preparation
    /// prewarms.
    pub fn catalog_assets(&self) -> Vec<String> {
        let mut out: Vec<String> = Vec::new();
        for e in &self.catalog {
            for asset in std::iter::once(&e.asset)
                .chain(e.candidates.iter().map(|c| &c.asset))
                .chain(std::iter::once(&e.zones))
                .chain(e.candidates.iter().map(|c| &c.zones))
            {
                if !asset.is_empty() && !out.contains(asset) {
                    out.push(asset.clone());
                }
            }
        }
        out
    }

    /// What the loaded pack asks for and this engine cannot give, one line
    /// each: an unknown technique or a missing file of a variant (spec 018,
    /// RF-4, RF-24). The pose is drawn with the previous level.
    pub fn notes(&self) -> &[String] {
        &self.notes
    }

    /// What the pack pose at `position` (1-based, file order) is drawn with in
    /// `state`, for a matcher that recognizes the pose itself. `ref_rgb` is
    /// already the one to tint against. `None` = the catalog has no such pose.
    pub fn pack_look(&self, position: u32, state: PoseState) -> Option<VariantChoice> {
        let i = self
            .catalog
            .binary_search_by_key(&position, |p| p.pack_pos)
            .ok()?;
        Some(self.look_of(&self.catalog[i], state))
    }

    /// The same for the live override at `index` (0-based, in the order added).
    pub fn override_look(&self, index: usize, state: PoseState) -> Option<VariantChoice> {
        Some(self.look_of(self.overrides.get(index)?, state))
    }

    fn look_of(&self, pose: &PoseEntry, state: PoseState) -> VariantChoice {
        let mut look = choose_variant_asset(pose, state, &self.sig_latch);
        if look.ref_rgb == [0; 3] {
            look.ref_rgb = pose.ref_rgb;
        }
        look
    }

    /// Returns the number of authored pose entries.
    pub fn catalog_len(&self) -> usize {
        self.catalog.len()
    }

    /// Adds a live pose override with priority over the pack catalog.
    ///
    /// When present, `rel` is parallel to `hashes` and enables instantiated
    /// matching at exact relative offsets.
    pub fn add_override(
        &mut self,
        hashes: Vec<u64>,
        rel: Option<Vec<(i16, i16)>>,
        max_w: u16,
        max_h: u16,
        asset: String,
    ) {
        self.add_override_variants(
            hashes,
            rel,
            None,
            None,
            max_w,
            max_h,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            asset,
            String::new(),
            Vec::new(),
        );
    }

    /// Adds a live pose override with variant candidates.
    ///
    /// The closest candidate to the observed anchor variant is selected, falling
    /// back to `default_asset`; an empty candidate list always uses the default.
    /// `dims` supplies per-member pixel sizes for off-screen tolerance,
    /// `base_mirror` describes the asset orientation relative to the capture,
    /// `ref_rgb` is the authored E1 tint reference, and `ref_line` supplies
    /// per-palette-line references.
    #[allow(clippy::too_many_arguments)]
    pub fn add_override_variants(
        &mut self,
        hashes: Vec<u64>,
        rel: Option<Vec<(i16, i16)>>,
        dims: Option<Vec<(i16, i16)>>,
        flips: Option<Vec<u8>>,
        max_w: u16,
        max_h: u16,
        base_mirror: u8,
        ref_rgb: [u8; 3],
        ref_line: [[u8; 3]; 4],
        default_asset: String,
        mask: String,
        candidates: Vec<PoseCandidate>,
    ) {
        if hashes.is_empty() {
            return;
        }
        let rel = match rel {
            Some(r) if r.len() == hashes.len() => Some(r),
            _ => None, // rel corrupto/ausente → legacy por set
        };
        let dims = match dims {
            Some(d) if d.len() == hashes.len() => Some(d),
            _ => None, // dims corruptas/ausentes → fallback del frame vivo
        };
        let flips = match flips {
            // Máscara & 3 como en parse_toml: un override vivo y el pack
            // resuelven igual aunque el ABI traiga bits fuera de rango.
            Some(f) if f.len() == hashes.len() => Some(f.into_iter().map(|x| x & 3).collect()),
            _ => None, // flips corruptos/ausentes → sin desempate
        };
        for c in &candidates {
            if c.key.sig != 0 {
                self.note_sig_mask(c.key.slots);
            }
        }
        let pose_key = pose_key_with_flips(&hashes, flips.as_deref());
        self.overrides.push(PoseEntry {
            hashes,
            rel,
            max_w,
            max_h,
            asset: default_asset,
            mask,
            zones: String::new(),
            pack_pos: 0,
            recognized_apart: false,
            candidates,
            dims,
            base_mirror,
            ref_rgb,
            ref_line,
            flips,
            pose_key,
        });
    }

    /// Completes the last override added with its colour zones: `zones` of the
    /// base asset and, for each candidate in order, its mask, zones and
    /// adjustments (spec 018). Extra or missing candidates are ignored.
    pub fn set_last_override_looks(
        &mut self,
        zones: String,
        looks: Vec<(String, String, ZoneAdjust)>,
    ) {
        if let Some(pose) = self.overrides.last_mut() {
            pose.zones = zones;
            for (c, (mask, zones, zone)) in pose.candidates.iter_mut().zip(looks) {
                c.mask = mask;
                c.zones = zones;
                c.zone = zone;
            }
        }
    }

    /// Leaves the recognition of the last override added to another matcher:
    /// [`Self::resolve`] skips it and [`Self::override_look`] still answers.
    pub fn set_last_override_recognized_apart(&mut self) {
        if let Some(pose) = self.overrides.last_mut() {
            pose.recognized_apart = true;
        }
    }

    /// Removes all live pose overrides.
    pub fn clear_overrides(&mut self) {
        self.overrides.clear();
    }
    /// Returns the number of live pose overrides.
    pub fn override_len(&self) -> usize {
        self.overrides.len()
    }

    /// Resolves whole-pose substitutions and claims their source occurrences.
    ///
    /// Instantiated poses are handled in two phases: enumerate all candidates
    /// whose members are present at exact offsets or provably off-screen, then
    /// greedily assign claims by observed evidence. Ties prefer more-specific
    /// poses and live overrides. Each instance emits one [`SpriteSub`] using its
    /// captured bounding box. Legacy set-only poses resolve afterward from the
    /// remaining unclaimed occurrences.
    pub fn resolve(&self, occs: &[SpriteOccurrence], claimed: &mut [bool]) -> Vec<SpriteSub> {
        self.resolve_with_owners(occs, claimed).0
    }

    /// Like [`Self::resolve`], also reporting which substitution claimed each
    /// occurrence.
    ///
    /// `owners[i]` is the index, into the returned substitutions, of the one
    /// whose pose claimed `occs[i]` in this call, or [`NO_OWNER`] when this call
    /// did not claim it. A pose split into palette groups maps each member to
    /// the quad of its own group. Claims are exactly those of [`Self::resolve`]
    /// (spec 002, RF-7.3: a replacement is related to its own member
    /// occurrences, never to an unrelated sprite).
    pub fn resolve_with_owners(
        &self,
        occs: &[SpriteOccurrence],
        claimed: &mut [bool],
    ) -> (Vec<SpriteSub>, Vec<u32>) {
        let mut owners = vec![NO_OWNER; occs.len()];
        let mut subs = Vec::new();
        if occs.is_empty() || (self.overrides.is_empty() && self.catalog.is_empty()) {
            return (subs, owners);
        }
        // Dims por hash desde el frame vivo (mismo hash = mismo gráfico = mismas
        // dims): los espejos EXACTOS por miembro las necesitan (abajo).
        let mut dims: HashMap<u64, (u8, u8)> = HashMap::new();
        for o in occs {
            dims.entry(o.hash).or_insert((o.w_tiles, o.h_tiles));
        }
        // Orden base (= desempate de la fase 2): la pose MÁS ESPECÍFICA (más
        // miembros) primero — si una pose chica es sub-arreglo de una grande,
        // a IGUAL evidencia la grande no debe perder miembros. Sort estable: a
        // igual cantidad, overrides (preview en vivo) siguen resolviendo antes
        // que el catálogo del pack.
        // Pre-filtrar por hashes presentes en el frame actual (`dims`) evita
        // ordenar e iterar miles de poses que no tienen ningún miembro en pantalla.
        let mut order: Vec<&PoseEntry> = self
            .overrides
            .iter()
            .chain(self.catalog.iter())
            .filter(|p| !p.recognized_apart && p.hashes.iter().any(|h| dims.contains_key(h)))
            .collect();
        order.sort_by_key(|p| std::cmp::Reverse(p.hashes.len()));
        // ---- Fase 1: enumerar instancias candidatas (sin reclamar) ----
        struct Cand<'p> {
            pose: &'p PoseEntry,
            arr_bits: u8,
            inst: Vec<usize>,                   // occs con hit REAL
            missing: Vec<(i16, i16, i16, i16)>, // ausentes tolerados (bbox)
            ///  miembros cuyo flip SAT observado coincide con el autorado
            /// XOR el espejo del arreglo (0 si la pose no trae flips). Decide
            /// la CARA entre arreglos de la misma pose.
            agree: u32,
            /// Grupo más grande de miembros con el mismo `observado ^ autorado`:
            /// cuántos miembros coinciden en flip RELATIVO, salvo un espejo
            /// global. Decide QUÉ pose entre variantes de los mismos sprites
            /// que sólo difieren en el flip de algún miembro. Sin flips vale
            /// `inst.len()` (neutro): unos flips desconocidos nunca separan, y
            /// con un solo acierto tampoco hay evidencia relativa.
            rel_agree: u32,
        }
        let mut cands: Vec<Cand> = Vec::new();
        for &pose in &order {
            if pose.hashes.is_empty() || !pose.hashes.iter().any(|h| dims.contains_key(h)) {
                continue;
            }
            if let Some(rel) = &pose.rel {
                // INSTANCIADA: cada occurrence del miembro 0 propone un origen; la
                // instancia matchea si TODOS los miembros están en origen+rel[i] con
                // su hash, sin reclamar. Puede haber varias instancias por frame.
                //
                // Flip-aware: la dirección es un ESTADO de la misma pose, no
                // una pose nueva (el hash ya es flip-normalizado h+v). Se prueban los
                // CUATRO arreglos: el capturado y sus espejos horizontal, vertical y
                // h+v. El espejo es EXACTO por miembro: x' = Wpx − x − w_i (dims
                // reales del gráfico, no la aprox. de tamaño uniforme — con miembros
                // MIXTOS la aprox. corría los descentrados y la cara espejada nunca
                // matcheaba completa: los pies de Tyris, 16px en un bbox de 32).
                // Dims de un miembro sin occ este frame → las AUTORADAS de la pose
                // (pose.dims); sin ésas, las del primer miembro visto (fallback
                // uniforme — adivina, y una cabeza 8×8 totalmente fuera juzgada
                // "parcialmente visible" con dims de 32px rompía el match en los
                // bordes). Sólo pesa en la tolerancia off-screen y el bbox.
                let fb: (u8, u8) = pose
                    .hashes
                    .iter()
                    .find_map(|h| dims.get(h))
                    .copied()
                    .unwrap_or((1, 1));
                let mpx: Vec<(i16, i16)> = pose
                    .hashes
                    .iter()
                    .enumerate()
                    .map(|(i, h)| match dims.get(h) {
                        Some(&(w, hh)) => ((w as i16) * 8, (hh as i16) * 8),
                        None => pose
                            .dims
                            .as_ref()
                            .map(|d| d[i])
                            .unwrap_or_else(|| ((fb.0 as i16) * 8, (fb.1 as i16) * 8)),
                    })
                    .collect();
                let wpx = rel
                    .iter()
                    .zip(&mpx)
                    .map(|(r, m)| r.0 + m.0)
                    .max()
                    .unwrap_or(0);
                let hpx = rel
                    .iter()
                    .zip(&mpx)
                    .map(|(r, m)| r.1 + m.1)
                    .max()
                    .unwrap_or(0);
                let mir_h: Vec<(i16, i16)> = rel
                    .iter()
                    .zip(&mpx)
                    .map(|(r, m)| (wpx - r.0 - m.0, r.1))
                    .collect();
                let mir_v: Vec<(i16, i16)> = rel
                    .iter()
                    .zip(&mpx)
                    .map(|(r, m)| (r.0, hpx - r.1 - m.1))
                    .collect();
                let mir_hv: Vec<(i16, i16)> = rel
                    .iter()
                    .zip(&mpx)
                    .map(|(r, m)| (wpx - r.0 - m.0, hpx - r.1 - m.1))
                    .collect();
                // Arreglos ÚNICOS (poses simétricas colapsan → sin pasadas
                // redundantes), cada uno con sus bits de espejo (0=capturado,
                // bit0=H, bit1=V) — viajan al sub para que el render dibuje la
                // cara canónica pre-volteada en las instancias espejadas.
                // Con flips autorados y 2+ miembros se conservan los CUATRO:
                // en una disposición simétrica el espejo coincide en posiciones
                // pero no en flips, y sólo el acuerdo de flips (fase 2) elige
                // la cara. Una pose de un solo sprite mantiene el descarte: el
                // render ya aplica el flip de la occurrence y el horneado
                // pre-espeja su HD.
                let keep_all = pose.flips.is_some() && pose.hashes.len() >= 2;
                let mut arrangements: Vec<(&[(i16, i16)], u8)> = vec![(rel.as_slice(), 0)];
                for (m, bits) in [
                    (mir_h.as_slice(), 1u8),
                    (mir_v.as_slice(), 2u8),
                    (mir_hv.as_slice(), 3u8),
                ] {
                    if keep_all || !arrangements.iter().any(|(a, _)| *a == m) {
                        arrangements.push((m, bits));
                    }
                }
                for (arrangement, arr_bits) in arrangements {
                    let mut tried: Vec<(i16, i16)> = Vec::new();
                    for a in 0..occs.len() {
                        if claimed[a] {
                            continue;
                        }
                        // cualquier miembro puede anclar (el 0 podría estar tapado en SAT raro)
                        let Some(k) = pose.hashes.iter().position(|&h| h == occs[a].hash) else {
                            continue;
                        };
                        let ox = occs[a].screen_x - arrangement[k].0;
                        let oy = occs[a].screen_y - arrangement[k].1;
                        if tried.contains(&(ox, oy)) {
                            continue;
                        }
                        tried.push((ox, oy));
                        // Tolerancia off-screen: un miembro AUSENTE se acepta sólo si
                        // su rect esperado (origen + rel, con SUS dims — mpx[i]) queda
                        // TOTALMENTE fuera del área visible (member_invisible →
                        // provablemente invisible; el personaje saliendo por un
                        // borde). Cualquier miembro visible ancla, así que la salida
                        // por cualquiera de los 4 bordes conserva un pivote. Los
                        // ausentes NO se reclaman pero SÍ engordan el bbox (el HD
                        // mantiene la geometría 1:1 de la captura y se extiende fuera
                        // de pantalla; el render recorta).
                        let mut inst: Vec<usize> = Vec::with_capacity(pose.hashes.len());
                        let mut missing: Vec<(i16, i16, i16, i16)> = Vec::new();
                        let mut ok = true;
                        // Cubos por `observado ^ autorado` (0..3): el cubo del
                        // espejo del arreglo es el acuerdo de CARA; el mayor,
                        // el acuerdo RELATIVO (identidad).
                        let mut buckets = [0u32; 4];
                        for (i, &h) in pose.hashes.iter().enumerate() {
                            let (wx, wy) = (ox + arrangement[i].0, oy + arrangement[i].1);
                            let (mw, mh) = mpx[i];
                            match occs.iter().enumerate().find(|(q, o)| {
                                !claimed[*q]
                                    && !inst.contains(q)
                                    && o.hash == h
                                    && o.screen_x == wx
                                    && o.screen_y == wy
                            }) {
                                Some((q, o)) => {
                                    inst.push(q);
                                    //  agreement de flips (poses con
                                    // flips autorados).
                                    if let Some(fl) = &pose.flips {
                                        let ob = (o.hflip & 1) | ((o.vflip & 1) << 1);
                                        buckets[((ob ^ fl[i]) & 3) as usize] += 1;
                                    }
                                }
                                None if self.member_invisible(
                                    wx,
                                    wy,
                                    (mw / 8).max(1) as u8,
                                    (mh / 8).max(1) as u8,
                                ) =>
                                {
                                    missing.push((wx, wy, mw, mh))
                                }
                                None => {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        if !ok || inst.is_empty() {
                            continue;
                        }
                        // occ.flip == member_flip ^ arr_bits ⇔ cubo arr_bits.
                        let agree = buckets[arr_bits as usize];
                        let rel_agree = if pose.flips.is_some() {
                            buckets.iter().copied().max().unwrap_or(0)
                        } else {
                            inst.len() as u32
                        };
                        cands.push(Cand {
                            pose,
                            arr_bits,
                            inst,
                            missing,
                            agree,
                            rel_agree,
                        });
                    }
                }
            }
        }
        // ---- Fase 2: asignación greedy por evidencia ----
        // Hits reales DESC: una instancia con 6 occs verificadas pesa más que
        // una de 16 miembros con 1 solo visible. Sort estable → a igual hits
        // queda el orden de la fase 1 (más miembros, overrides primero).
        // A IGUAL evidencia gana primero la pose cuyos flips RELATIVOS
        // coinciden con los observados (rel_agree): entre variantes de los
        // mismos sprites que sólo difieren en el flip de algún miembro decide
        // la identidad, y unos flips guardados corridos por un XOR global
        // siguen identificando su variante. Después, el arreglo cuyo flip SAT
        // observado coincide con los autorados (occ.flip == member_flip^arr_bits)
        // -> resuelve la cara ambigua de instancias PARCIALES al borde y de
        // disposiciones simétricas. Una pose sin flips tiene rel_agree neutro
        // (= hits) y agree 0: frente a otra pose decide sólo el acuerdo
        // ABSOLUTO, como antes; una pose con flips cuyo flip relativo NO
        // coincide cede ante ella.
        cands.sort_by_key(|c| {
            (
                std::cmp::Reverse(c.inst.len()),
                std::cmp::Reverse(c.rel_agree),
                std::cmp::Reverse(c.agree),
            )
        });
        for c in cands {
            // Algún miembro ya reclamado por una instancia con más evidencia →
            // esta candidata cae (las anclas alternativas de su pose ya fueron
            // enumeradas como candidatas propias en la fase 1).
            if c.inst.iter().any(|&i| claimed[i]) {
                continue;
            }
            let Cand {
                pose,
                arr_bits,
                inst,
                missing,
                ..
            } = c;
            let (mut x0, mut y0, mut x1, mut y1) = (i16::MAX, i16::MAX, i16::MIN, i16::MIN);
            for &i in &inst {
                let o = &occs[i];
                x0 = x0.min(o.screen_x);
                y0 = y0.min(o.screen_y);
                x1 = x1.max(o.screen_x.saturating_add((o.w_tiles as i16) * 8));
                y1 = y1.max(o.screen_y.saturating_add((o.h_tiles as i16) * 8));
            }
            for &(wx, wy, mw, mh) in &missing {
                x0 = x0.min(wx);
                y0 = y0.min(wy);
                x1 = x1.max(wx.saturating_add(mw));
                y1 = y1.max(wy.saturating_add(mh));
            }
            // Ancla = miembro 0 (hash[0]); su variante observada (incluido
            // el hflip de la cara espejada) elige el candidato (paso 2).
            // La máscara de Vestuario sólo acompaña al asset BASE, o es propia
            // de la variante (`inherited`).
            let anchor = &occs[inst[0]];
            let choice = choose_variant_asset(
                pose,
                PoseState {
                    palette: anchor.palette,
                    hflip: anchor.hflip,
                    vflip: anchor.vflip,
                    // Con candidatos y sin flips de captura, el arreglo de una
                    // pose simétrica no dice la cara: la dice el ancla.
                    face: if pose.candidates.is_empty() || pose.flips.is_some() {
                        arr_bits
                    } else {
                        (anchor.hflip & 1) | ((anchor.vflip & 1) << 1)
                    },
                },
                &self.sig_latch,
            );
            for &i in &inst {
                claimed[i] = true;
            }
            let w = ((x1 - x0) / 8).clamp(1, 255) as u8;
            let h = ((y1 - y0) / 8).clamp(1, 255) as u8;
            let mirror = choice.synth_mirror;
            // opción A: miembros en LÍNEAS de paleta distintas →
            // un quad POR GRUPO, cada uno con su porción UV del asset,
            // su línea y su ref — el tinte E1 (por sub) sigue cada
            // línea por separado. Grupos con solape >15% del área del
            // menor (miembros intercalados) → quad único del ancla
            // (comportamiento previo). El flip viaja pre-volteado en
            // la textura → la proporción en espacio de pantalla vale
            // para cualquier cara.
            let mut groups: Vec<(u8, i16, i16, i16, i16)> = Vec::new();
            for &i in &inst {
                let o = &occs[i];
                let (gx0, gy0) = (o.screen_x, o.screen_y);
                let gx1 = o.screen_x.saturating_add((o.w_tiles as i16) * 8);
                let gy1 = o.screen_y.saturating_add((o.h_tiles as i16) * 8);
                match groups.iter_mut().find(|g| g.0 == o.palette) {
                    Some(g) => {
                        g.1 = g.1.min(gx0);
                        g.2 = g.2.min(gy0);
                        g.3 = g.3.max(gx1);
                        g.4 = g.4.max(gy1);
                    }
                    None => groups.push((o.palette, gx0, gy0, gx1, gy1)),
                }
            }
            let mut disjoint = groups.len() > 1;
            'ov: for a2 in 0..groups.len() {
                for b2 in a2 + 1..groups.len() {
                    let (ga, gb) = (&groups[a2], &groups[b2]);
                    let iw = (ga.3.min(gb.3) - ga.1.max(gb.1)).max(0) as i32;
                    let ih = (ga.4.min(gb.4) - ga.2.max(gb.2)).max(0) as i32;
                    let aa = ((ga.3 - ga.1) as i32) * ((ga.4 - ga.2) as i32);
                    let ab = ((gb.3 - gb.1) as i32) * ((gb.4 - gb.2) as i32);
                    if iw * ih * 100 > aa.min(ab).max(1) * 15 {
                        disjoint = false;
                        break 'ov;
                    }
                }
            }
            // Ref de un grupo: la autorada de SU línea; el grupo del
            // ancla cae a la ref clásica de la pose; sin nada → [0,0,0]
            // (peak-hold escalar de su línea, comportamiento previo).
            let anchor_pal = occs[inst[0]].palette;
            // El candidato elegido manda en la línea del ancla.
            let anchor_ref = if choice.ref_rgb != [0; 3] {
                choice.ref_rgb
            } else {
                pose.ref_rgb
            };
            let ref_of = |pal: u8| -> [u8; 3] {
                if pal == anchor_pal && choice.ref_rgb != [0; 3] {
                    return choice.ref_rgb;
                }
                let r = pose.ref_line[(pal & 3) as usize];
                if r[0] | r[1] | r[2] != 0 {
                    r
                } else if pal == anchor_pal {
                    pose.ref_rgb
                } else {
                    [0, 0, 0]
                }
            };
            // Dueño de cada miembro: el quad de SU grupo de paleta (o el único).
            let first_sub = subs.len();
            for &i in &inst {
                let offset = if disjoint {
                    groups
                        .iter()
                        .position(|g| g.0 == occs[i].palette)
                        .unwrap_or(0)
                } else {
                    0
                };
                owners[i] = (first_sub + offset) as u32;
            }
            if disjoint {
                let (fw, fh) = ((x1 - x0).max(1) as f32, (y1 - y0).max(1) as f32);
                for g in &groups {
                    subs.push(SpriteSub {
                        asset_path: choice.asset.clone(),
                        screen_x: g.1,
                        screen_y: g.2,
                        w_tiles: ((g.3 - g.1) / 8).clamp(1, 255) as u8,
                        h_tiles: ((g.4 - g.2) / 8).clamp(1, 255) as u8,
                        w_px: (g.3 - g.1).max(1) as u16,
                        h_px: (g.4 - g.2).max(1) as u16,
                        mirror,
                        palette: g.0,
                        pose_key: pose.pose_key,
                        synth_pal: choice.synth_pal,
                        ref_rgb: ref_of(g.0),
                        u0: (g.1 - x0) as f32 / fw,
                        v0: (g.2 - y0) as f32 / fh,
                        uw: (g.3 - g.1) as f32 / fw,
                        vh: (g.4 - g.2) as f32 / fh,
                        mask_path: choice.mask.clone(),
                        zones_path: choice.zones.clone(),
                        zone: choice.zone,
                    });
                }
            } else {
                subs.push(SpriteSub {
                    asset_path: choice.asset,
                    screen_x: x0,
                    screen_y: y0,
                    w_tiles: w,
                    h_tiles: h,
                    w_px: (x1 - x0).max(1) as u16, // bbox EXACTO (no tile-múltiplo)
                    h_px: (y1 - y0).max(1) as u16,
                    mirror,
                    palette: anchor_pal, // ancla = miembro 0
                    pose_key: pose.pose_key,
                    synth_pal: choice.synth_pal,
                    ref_rgb: anchor_ref,
                    u0: 0.0,
                    v0: 0.0,
                    uw: 1.0,
                    vh: 1.0,
                    mask_path: choice.mask,
                    zones_path: choice.zones,
                    zone: choice.zone,
                });
            }
        }
        // ---- LEGACY por set de hashes (packs sin rel), sobre lo restante ----
        for &pose in &order {
            if pose.hashes.is_empty() || pose.rel.is_some() {
                continue;
            }
            let want: HashSet<u64> = pose.hashes.iter().copied().collect();
            let members: Vec<usize> = occs
                .iter()
                .enumerate()
                .filter(|(i, o)| !claimed[*i] && want.contains(&o.hash))
                .map(|(i, _)| i)
                .collect();
            // Requiere que TODOS los hashes distintos de la pose estén presentes.
            let present: HashSet<u64> = members.iter().map(|&i| occs[i].hash).collect();
            if present.len() != want.len() {
                continue;
            }
            let (mut x0, mut y0, mut x1, mut y1) = (i16::MAX, i16::MAX, i16::MIN, i16::MIN);
            for &i in &members {
                let o = &occs[i];
                x0 = x0.min(o.screen_x);
                y0 = y0.min(o.screen_y);
                x1 = x1.max(o.screen_x.saturating_add((o.w_tiles as i16) * 8));
                y1 = y1.max(o.screen_y.saturating_add((o.h_tiles as i16) * 8));
            }
            // GUARD: rechazar el "gigante". Si los hashes aparecen DISPERSOS (pose mal
            // mapeada, p.ej. hashes que son plumas cayendo), el bbox unión excede por
            // mucho el tamaño de captura → no es la pose, se salta (queda el original).
            if pose.max_w > 0 && pose.max_h > 0 {
                let uw = (x1 - x0).max(0) as u32;
                let uh = (y1 - y0).max(0) as u32;
                if uw > (pose.max_w as u32) * 2 || uh > (pose.max_h as u32) * 2 {
                    continue;
                }
            }
            // Ancla = primer miembro presente; su variante elige el candidato.
            let anchor = &occs[members[0]];
            let choice = choose_variant_asset(
                pose,
                PoseState {
                    palette: anchor.palette,
                    hflip: anchor.hflip,
                    vflip: anchor.vflip,
                    face: (anchor.hflip & 1) | ((anchor.vflip & 1) << 1),
                },
                &self.sig_latch,
            );
            for &i in &members {
                claimed[i] = true;
                owners[i] = subs.len() as u32;
            }
            let w = ((x1 - x0) / 8).clamp(1, 255) as u8;
            let h = ((y1 - y0) / 8).clamp(1, 255) as u8;
            subs.push(SpriteSub {
                asset_path: choice.asset,
                screen_x: x0,
                screen_y: y0,
                w_tiles: w,
                h_tiles: h,
                w_px: (x1 - x0).max(1) as u16, // bbox EXACTO (no tile-múltiplo)
                h_px: (y1 - y0).max(1) as u16,
                // Legacy sin arreglo detectable: sólo el espejo de síntesis del
                // candidato; sin candidatos queda 0 como antes.
                mirror: if pose.candidates.is_empty() {
                    0
                } else {
                    choice.synth_mirror
                },
                palette: occs[members[0]].palette, // ancla = primer miembro
                pose_key: pose.pose_key,
                synth_pal: choice.synth_pal,
                ref_rgb: if choice.ref_rgb != [0; 3] {
                    choice.ref_rgb
                } else {
                    pose.ref_rgb
                },
                u0: 0.0,
                v0: 0.0,
                uw: 1.0,
                vh: 1.0, // legacy: quad completo
                mask_path: choice.mask,
                zones_path: choice.zones,
                zone: choice.zone,
            });
        }
        (subs, owners)
    }

    /// `pose_substitutions.toml` del pack — modelo COMPLETO de pose (paridad
    /// con el canal en vivo del Lab): `rel`/`dims` = pares "x,y|x,y|…"
    /// paralelos a hashes (presentes → matching INSTANCIADO), `max_w/max_h` =
    /// guard anti-gigante del legacy, `flip` = cara del asset ("h"/"v"/"hv"),
    /// `ref` = referencia autorada del tinte E1 ("r,g,b" 0-255), y
    /// `[[pose.variant]]` = candidatos por variante (palette/hflip/vflip, -1 =
    /// cualquiera + asset). Todos opcionales → un pack viejo (hashes + asset)
    /// carga igual con la semántica legacy por set.
    ///
    /// Spec 018: la variante dice sólo lo que cambia. `asset` es opcional,
    /// `mask`/`zones` son los de su imagen y `zone0`…`zone3` = "h,s,v" ajustan
    /// el color de cada zona. `technique` nombra con qué se dibuja; una que el
    /// motor no conoce queda en `notes` y se usa el nivel anterior.
    fn parse_toml(&mut self, s: &str) {
        #[derive(serde::Deserialize)]
        struct VariantT {
            palette: Option<i8>,
            hflip: Option<i8>,
            vflip: Option<i8>,
            ///  identidad por contenido — slots marcados ("9|10|11") +
            /// firma xxh3 del contenido estable de esos slots ("0x…").
            slots: Option<String>,
            sig: Option<String>,
            /// Referencia de tinte de SU paleta, "r,g,b" (spec 018). Ausente =
            /// la de la pose, como en los packs anteriores.
            #[serde(rename = "ref")]
            ref_rgb: Option<String>,
            asset: Option<String>,
            mask: Option<String>,
            // `Value`: un tipo inesperado (un formato futuro) no puede tirar
            // abajo el archivo entero (RF-24).
            zones: Option<toml::Value>,
            zone0: Option<toml::Value>,
            zone1: Option<toml::Value>,
            zone2: Option<toml::Value>,
            zone3: Option<toml::Value>,
            technique: Option<toml::Value>,
        }
        #[derive(serde::Deserialize)]
        struct PoseT {
            #[serde(default)]
            hashes: Vec<String>,
            asset: Option<String>,
            /// Miembros v2: los lee el matcher v2; acá sólo dicen que la pose
            /// existe aunque no traiga `hashes`.
            members: Option<toml::Value>,
            zones: Option<toml::Value>,
            technique: Option<toml::Value>,
            rel: Option<String>,
            dims: Option<String>,
            ///  flips SAT por miembro al capturar — "f|f|..." (bit0 H,
            /// bit1 V), paralelo a hashes. Ausente = pack viejo.
            flips: Option<String>,
            max_w: Option<u16>,
            max_h: Option<u16>,
            flip: Option<String>,
            #[serde(rename = "ref")]
            ref_rgb: Option<String>,
            ///  refs E1 por línea de paleta — "L:r,g,b|L:r,g,b" (L = 0-3).
            refs: Option<String>,
            /// Vestuario: asset id de la máscara de tinte del BASE.
            mask: Option<String>,
            #[serde(rename = "variant")]
            variants: Option<Vec<VariantT>>,
        }
        #[derive(serde::Deserialize)]
        struct PoseFile {
            #[serde(rename = "pose")]
            poses: Option<Vec<PoseT>>,
        }
        fn parse_pairs(v: &str) -> Vec<(i16, i16)> {
            v.split('|')
                .filter_map(|one| {
                    let mut it = one.split(',');
                    let a = it.next()?.trim().parse::<i16>().ok()?;
                    let b = it.next()?.trim().parse::<i16>().ok()?;
                    Some((a, b))
                })
                .collect()
        }
        if let Ok(file) = toml::from_str::<PoseFile>(s) {
            let text = |v: Option<toml::Value>| {
                v.and_then(|v| v.as_str().map(str::to_string))
                    .unwrap_or_default()
            };
            let unknown =
                |t: &Option<toml::Value>| t.as_ref().is_some_and(|t| !is_known_pose_technique(t));
            for (i, e) in file.poses.unwrap_or_default().into_iter().enumerate() {
                let pack_pos = i as u32 + 1;
                if unknown(&e.technique) {
                    self.notes.push(format!(
                        "pose {pack_pos}: this engine does not know its technique; {}",
                        if e.asset.is_some() {
                            "its base image is used"
                        } else {
                            "the original is kept"
                        }
                    ));
                }
                let hashes: Vec<u64> = e
                    .hashes
                    .iter()
                    .filter_map(|p| {
                        let hex = p.trim().trim_start_matches("0x").trim_start_matches("0X");
                        u64::from_str_radix(hex, 16).ok()
                    })
                    .collect();
                if hashes.is_empty() && e.members.is_none() {
                    continue;
                }
                let n = hashes.len();
                let rel = e.rel.as_deref().map(parse_pairs).filter(|r| r.len() == n);
                let dims = e.dims.as_deref().map(parse_pairs).filter(|d| d.len() == n);
                let flips = e
                    .flips
                    .as_deref()
                    .map(|v| {
                        v.split('|')
                            .map(|one| one.trim().parse::<u8>().unwrap_or(0) & 3)
                            .collect::<Vec<u8>>()
                    })
                    .filter(|f| f.len() == n);
                let base_mirror = e
                    .flip
                    .map(|f| (f.contains('h') as u8) | ((f.contains('v') as u8) << 1))
                    .unwrap_or(0);
                let ref_rgb = e.ref_rgb.as_deref().map(parse_rgb).unwrap_or_default();
                let mut ref_line = [[0u8; 3]; 4];
                if let Some(rs) = e.refs.as_deref() {
                    for one in rs.split('|') {
                        let Some((l, rgb)) = one.split_once(':') else {
                            continue;
                        };
                        let Ok(l) = l.trim().parse::<usize>() else {
                            continue;
                        };
                        if l > 3 {
                            continue;
                        }
                        let mut it = rgb.split(',').map(|x| x.trim().parse::<u8>().unwrap_or(0));
                        for c in &mut ref_line[l] {
                            *c = it.next().unwrap_or(0);
                        }
                    }
                }
                let candidates: Vec<PoseCandidate> = e
                    .variants
                    .unwrap_or_default()
                    .into_iter()
                    .filter(|v| {
                        if !unknown(&v.technique) {
                            return true;
                        }
                        // Lo que traiga del nivel anterior, o la base.
                        let own = v.asset.is_some()
                            || [&v.zone0, &v.zone1, &v.zone2, &v.zone3]
                                .iter()
                                .any(|z| z.is_some());
                        self.notes.push(format!(
                            "pose {pack_pos}: this engine does not know the technique of a \
                             variant; {}",
                            if own {
                                "its image is used"
                            } else {
                                "the base is used"
                            }
                        ));
                        own
                    })
                    .map(|v| {
                        let slots = v
                            .slots
                            .as_deref()
                            .map(|sl| {
                                sl.split('|')
                                    .filter_map(|x| x.trim().parse::<u8>().ok())
                                    .filter(|&x| x < 16)
                                    .fold(0u16, |m, x| m | (1 << x))
                            })
                            .unwrap_or(0);
                        let sig = v
                            .sig
                            .as_deref()
                            .map(|x| {
                                let hex =
                                    x.trim().trim_start_matches("0x").trim_start_matches("0X");
                                u64::from_str_radix(hex, 16).unwrap_or(0)
                            })
                            .unwrap_or(0);
                        PoseCandidate {
                            key: VariantKey {
                                palette: v.palette.unwrap_or(-1),
                                hflip: v.hflip.unwrap_or(-1),
                                vflip: v.vflip.unwrap_or(-1),
                                slots,
                                sig,
                            },
                            ref_rgb: v.ref_rgb.as_deref().map(parse_rgb).unwrap_or_default(),
                            asset: v.asset.unwrap_or_default(),
                            mask: v.mask.unwrap_or_default(),
                            zones: text(v.zones),
                            zone: [v.zone0, v.zone1, v.zone2, v.zone3]
                                .map(|z| ColorAdjust::parse(&text(z))),
                        }
                    })
                    .collect();
                for c in &candidates {
                    if c.key.sig != 0 {
                        self.note_sig_mask(c.key.slots);
                    }
                }
                let pose_key = pose_key_with_flips(&hashes, flips.as_deref());
                self.catalog.push(PoseEntry {
                    hashes,
                    rel,
                    dims,
                    flips,
                    max_w: e.max_w.unwrap_or(0),
                    max_h: e.max_h.unwrap_or(0),
                    asset: e.asset.unwrap_or_default(),
                    mask: e.mask.unwrap_or_default(),
                    zones: text(e.zones),
                    pack_pos,
                    recognized_apart: false,
                    candidates,
                    base_mirror,
                    ref_rgb,
                    ref_line,
                    pose_key,
                });
            }
        }
    }
}

impl Default for PoseSetSubstitutor {
    fn default() -> Self {
        Self::new()
    }
}

// ---------------------------------------------------------------------------
// TweenPlayer (CU-AN in-betweens) — playback POR TIEMPO de los dibujos intermedios,
// disparado por el cambio de config. El juego cambia de pose A→B instantáneo; el HD
// quiere mostrar los intermedios (B1…Bn) en el TIEMPO antes de sostener B. Opera
// como FILTRO sobre el HD ya resuelto: dado el `target` (lo que la sustitución eligió
// este frame), cuando el target CAMBIA arranca la secuencia de intermedios de ese
// target y los emite por `TWEEN_TICKS` ticks cada uno; al terminar, sostiene el target.
// Desacoplado de la detección de pose: trabaja al nivel de asset.
// ---------------------------------------------------------------------------
const TWEEN_TICKS: u32 = 3; // ticks por frame intermedio (default)
const TRACK_RADIUS2: i64 = 48 * 48; // matching sub→track por centro (px²)
const TRACK_TTL: u64 = 30; // frames sin ver → expira (parpadeos del VDP)
const MAX_TRACKS: usize = 64;

#[derive(Clone)]
struct TweenSeq {
    frames: Vec<String>,
    ticks: u32,
}

/// Una INSTANCIA trackeada (personaje en pantalla): identidad = pose_key +
/// posición. `last_target` = último asset RESUELTO (post-sustitución,
/// pre-tween) — el `from` del próximo lookup; un tween interrumpido usa el
/// target anterior, nunca el intermedio en curso.
struct TweenTrack {
    pose_key: u64,
    cx: i64,
    cy: i64,
    last_target: String,
    frames: Vec<String>, // secuencia activa ([] = sin tween)
    idx: usize,
    timer: u32,
    ticks: u32,
    last_seen: u64,
}

/// Plays authored in-between frames for asset transitions.
///
/// Sequences are cataloged by exact `(from, target)` pairs or target wildcards
/// and tracked independently per on-screen instance. Live overrides take priority
/// over pack data. In-between frames replace the beginning of the target hold and
/// are interrupted if the target changes again.
pub struct TweenPlayer {
    pairs: HashMap<(String, String), TweenSeq>, // (from, target) exactos
    wildcard: HashMap<String, TweenSeq>,        // target → comodín
    ov_pairs: HashMap<(String, String), TweenSeq>, // canal vivo del Lab
    ov_wildcard: HashMap<String, TweenSeq>,
    tracks: Vec<TweenTrack>,
    frame: u64,
}

impl TweenPlayer {
    /// Creates an empty in-between catalog with no active instance tracks.
    pub fn new() -> Self {
        Self {
            pairs: HashMap::new(),
            wildcard: HashMap::new(),
            ov_pairs: HashMap::new(),
            ov_wildcard: HashMap::new(),
            tracks: Vec::new(),
            frame: 0,
        }
    }

    /// Loads transition sequences from `tween_sequences.toml` in a pack.
    pub fn load_from_pack(&mut self, pack: &crate::archive_vfs::AyArchive) {
        self.pairs.clear();
        self.wildcard.clear();
        self.clear_state();
        if let Some(data) = pack.read("tween_sequences.toml")
            && let Ok(s) = std::str::from_utf8(&data)
        {
            self.parse_toml(s);
        }
    }

    /// Returns the number of exact-pair and wildcard transition sequences.
    pub fn catalog_len(&self) -> usize {
        self.pairs.len() + self.wildcard.len()
    }

    /// Registers a live transition override; `None` makes `from` a wildcard.
    pub fn set_override(
        &mut self,
        from: Option<&str>,
        target: &str,
        frames: Vec<String>,
        ticks: u32,
    ) {
        if frames.is_empty() {
            return;
        }
        let seq = TweenSeq {
            frames,
            ticks: ticks.max(1),
        };
        match from {
            Some(f) => {
                self.ov_pairs
                    .insert((f.to_string(), target.to_string()), seq);
            }
            None => {
                self.ov_wildcard.insert(target.to_string(), seq);
            }
        }
    }
    /// Removes all live transition overrides.
    pub fn clear_overrides(&mut self) {
        self.ov_pairs.clear();
        self.ov_wildcard.clear();
    }

    /// Discards all per-instance playback state after a seek or source change.
    pub fn clear_state(&mut self) {
        self.tracks.clear();
        self.frame = 0;
    }

    const STATE_MAGIC: &'static [u8; 8] = b"AYTWNST\0";
    const STATE_VERSION: u16 = 1;
    /// Longest in-between sequence a restored track may carry.
    const STATE_FRAME_LIMIT: usize = 1024;

    /// Serializes the per-instance playback state: the frame counter and every
    /// tracked instance, in order, with its in-between in progress (spec 002,
    /// contracts.md C4 `sprite_tweens`). The catalog and the live overrides
    /// are configuration and are not included.
    pub fn save_state(&self) -> Vec<u8> {
        let mut w = StateWriter::new(Self::STATE_MAGIC, Self::STATE_VERSION);
        w.u64(self.frame);
        w.count(self.tracks.len());
        for t in &self.tracks {
            w.u64(t.pose_key);
            w.i64(t.cx);
            w.i64(t.cy);
            w.str(&t.last_target);
            w.count(t.frames.len());
            for frame in &t.frames {
                w.str(frame);
            }
            w.count(t.idx);
            w.u32(t.timer);
            w.u32(t.ticks);
            w.u64(t.last_seen);
        }
        w.finish()
    }

    fn parse_state(payload: &[u8]) -> Option<(u64, Vec<TweenTrack>)> {
        let mut r = StateReader::open(payload, Self::STATE_MAGIC, Self::STATE_VERSION)?;
        let frame = r.u64()?;
        let n = r.count(MAX_TRACKS)?;
        let mut tracks = Vec::with_capacity(n);
        for _ in 0..n {
            let pose_key = r.u64()?;
            let cx = r.i64()?;
            let cy = r.i64()?;
            let last_target = r.str()?;
            let n_frames = r.count(Self::STATE_FRAME_LIMIT)?;
            let mut frames = Vec::with_capacity(n_frames);
            for _ in 0..n_frames {
                frames.push(r.str()?);
            }
            let idx = r.count(Self::STATE_FRAME_LIMIT)?;
            let timer = r.u32()?;
            let ticks = r.u32()?;
            let last_seen = r.u64()?;
            // The invariants begin_frame and resolve keep.
            let idx_ok = if frames.is_empty() {
                idx == 0
            } else {
                idx < frames.len()
            };
            if !idx_ok || ticks == 0 || timer >= ticks || last_seen > frame {
                return None;
            }
            tracks.push(TweenTrack {
                pose_key,
                cx,
                cy,
                last_target,
                frames,
                idx,
                timer,
                ticks,
                last_seen,
            });
        }
        r.finish()?;
        Some((frame, tracks))
    }

    /// Whether `payload` is a complete tween state this version can restore.
    pub fn validate_state(payload: &[u8]) -> bool {
        Self::parse_state(payload).is_some()
    }

    /// Replaces the per-instance playback state only when the whole payload
    /// is valid.
    pub fn restore_state(&mut self, payload: &[u8]) -> bool {
        match Self::parse_state(payload) {
            Some((frame, tracks)) => {
                self.frame = frame;
                self.tracks = tracks;
                true
            }
            None => false,
        }
    }

    /// Escalera: par exacto (vivo > pack) > comodín (vivo > pack) > None.
    fn lookup(&self, from: &str, target: &str) -> Option<&TweenSeq> {
        let key = (from.to_string(), target.to_string());
        self.ov_pairs
            .get(&key)
            .or_else(|| self.pairs.get(&key))
            .or_else(|| self.ov_wildcard.get(target))
            .or_else(|| self.wildcard.get(target))
    }

    /// Advances active transition timers and expires stale instance tracks.
    ///
    /// Call once per frame before resolving instances.
    pub fn begin_frame(&mut self) {
        self.frame += 1;
        let now = self.frame;
        self.tracks
            .retain(|t| now.saturating_sub(t.last_seen) <= TRACK_TTL);
        for t in &mut self.tracks {
            if t.idx < t.frames.len() {
                t.timer += 1;
                if t.timer >= t.ticks {
                    t.timer = 0;
                    t.idx += 1;
                    if t.idx >= t.frames.len() {
                        t.frames.clear();
                        t.idx = 0;
                    }
                }
            }
        }
    }

    /// Track más cercano al centro (radio TRACK_RADIUS2; desempate por
    /// pose_key igual). Sin candidato → track nuevo (cap: recicla el más viejo).
    fn find_track(&mut self, pose_key: u64, cx: i64, cy: i64) -> usize {
        let mut best: Option<(usize, i64, bool)> = None; // (idx, dist², same_key)
        for (i, t) in self.tracks.iter().enumerate() {
            let d = (t.cx - cx) * (t.cx - cx) + (t.cy - cy) * (t.cy - cy);
            if d > TRACK_RADIUS2 {
                continue;
            }
            let same = t.pose_key == pose_key;
            let better = match best {
                None => true,
                Some((_, bd, bsame)) => (same && !bsame) || (same == bsame && d < bd),
            };
            if better {
                best = Some((i, d, same));
            }
        }
        if let Some((i, _, _)) = best {
            return i;
        }
        if self.tracks.len() >= MAX_TRACKS {
            let oldest = self
                .tracks
                .iter()
                .enumerate()
                .min_by_key(|(_, t)| t.last_seen)
                .map(|(i, _)| i)
                .unwrap_or(0);
            self.tracks.remove(oldest);
        }
        self.tracks.push(TweenTrack {
            pose_key,
            cx,
            cy,
            last_target: String::new(),
            frames: Vec::new(),
            idx: 0,
            timer: 0,
            ticks: TWEEN_TICKS,
            last_seen: self.frame,
        });
        self.tracks.len() - 1
    }

    /// Resolves the asset to render for one instance on the current frame.
    ///
    /// `target` is the already resolved HD asset; `pose_key` and the bounding-box
    /// center identify the instance. The result is the active in-between frame or
    /// `target`. A transition starts only when the tracked pose identity changes,
    /// so palette variants within one pose do not trigger false transitions.
    pub fn resolve(&mut self, target: &str, pose_key: u64, cx: i64, cy: i64) -> String {
        let ti = self.find_track(pose_key, cx, cy);
        let changed_pose =
            self.tracks[ti].pose_key != pose_key && !self.tracks[ti].last_target.is_empty();
        let changed_target = self.tracks[ti].last_target != target;
        if changed_target {
            let seq = if changed_pose {
                self.lookup(&self.tracks[ti].last_target.clone(), target)
                    .cloned()
            } else {
                None
            };
            let t = &mut self.tracks[ti];
            match seq {
                Some(s) => {
                    t.frames = s.frames;
                    t.ticks = s.ticks;
                }
                None => t.frames.clear(), // pop directo (o misma pose: corta)
            }
            t.idx = 0;
            t.timer = 0;
            t.last_target = target.to_string();
        }
        let now = self.frame;
        let t = &mut self.tracks[ti];
        t.pose_key = pose_key;
        t.cx = cx;
        t.cy = cy;
        t.last_seen = now;
        if t.idx < t.frames.len() {
            t.frames[t.idx].clone()
        } else {
            target.to_string()
        }
    }

    fn parse_toml(&mut self, s: &str) {
        // v2: `from` (opcional, ausente = comodín) + `ticks` (opcional, 3).
        // El shape v1 (target + frames) sigue parseando como comodín a 3 ticks.
        #[derive(serde::Deserialize)]
        struct TweenT {
            target: String,
            from: Option<String>,
            frames: Vec<String>,
            ticks: Option<u32>,
        }
        #[derive(serde::Deserialize)]
        struct TweenFile {
            #[serde(rename = "tween")]
            tweens: Option<Vec<TweenT>>,
        }
        if let Ok(file) = toml::from_str::<TweenFile>(s) {
            for t in file.tweens.unwrap_or_default() {
                if t.frames.is_empty() {
                    continue;
                }
                let seq = TweenSeq {
                    frames: t.frames,
                    ticks: t.ticks.unwrap_or(TWEEN_TICKS).max(1),
                };
                match t.from {
                    Some(f) => {
                        self.pairs.insert((f, t.target), seq);
                    }
                    None => {
                        self.wildcard.insert(t.target, seq);
                    }
                }
            }
        }
    }
}

impl Default for TweenPlayer {
    fn default() -> Self {
        Self::new()
    }
}

// ---------------------------------------------------------------------------
// Unit tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;

    /// Escribe un word del 68k en el layout del BUFFER del fork: little-endian
    /// (el buffer viene word-swapped en hosts LE; leer LE reconstruye el word
    /// big-endian del bus — la convención de process_vram / rd16 / vrd16).
    fn wr16(vram: &mut [u8], off: usize, w: u16) {
        vram[off] = (w & 0xFF) as u8;
        vram[off + 1] = (w >> 8) as u8;
    }

    /// Build a minimal 64KB VRAM buffer with one sprite entry in the SAT
    /// and its tile data (fork-buffer word layout).
    fn make_vram(
        tile_idx: usize,
        x: i16,
        y: i16,
        w: u8,
        h: u8,
        pattern: u8, // fill the tile(s) with this byte
    ) -> Vec<u8> {
        let mut vram = vec![0u8; 65536];

        // Fill tile data.
        for t in 0..(w as usize * h as usize) {
            let off = (tile_idx + t) * VRAM_TILE_BYTES;
            for b in &mut vram[off..off + VRAM_TILE_BYTES] {
                *b = pattern;
            }
        }

        // Write SAT entry 0 at SAT_BASE_H40 (4 words: Y · size|link · attr · X).
        let e = SAT_BASE_H40;
        wr16(&mut vram, e, (y + SPRITE_COORD_OFFSET) as u16 & 0x3FF);
        wr16(
            &mut vram,
            e + 2,
            (((w - 1) as u16) << 10) | (((h - 1) as u16) << 8),
        ); // link = 0
        wr16(&mut vram, e + 4, tile_idx as u16 & 0x7FF); // sin flips
        wr16(&mut vram, e + 6, (x + SPRITE_COORD_OFFSET) as u16 & 0x1FF);

        vram
    }

    /// Write an `n`-sprite link chain at `base`: slot i links to i+1, the last
    /// links to 0 (end of chain). All sprites are 1×1, on-screen, with distinct
    /// tile data (tile `1+i`, kept clear of both the SAT regions used in tests).
    fn write_chain(vram: &mut [u8], base: usize, n: usize) {
        for i in 0..n {
            let tile_idx = 1 + i;
            let toff = tile_idx * VRAM_TILE_BYTES;
            for b in &mut vram[toff..toff + VRAM_TILE_BYTES] {
                *b = 0x10 + i as u8;
            }

            let e = base + i * SAT_ENTRY_SIZE;
            let x = 32 + (i as i16) * 8; // spread out, all on visible screen
            let y = 48 + (i as i16) * 4;
            let link = if i + 1 < n { (i as u16) + 1 } else { 0 };
            wr16(vram, e, (y + SPRITE_COORD_OFFSET) as u16);
            wr16(vram, e + 2, link); // 1×1 sprite (size = 0)
            wr16(vram, e + 4, tile_idx as u16 & 0x7FF);
            wr16(vram, e + 6, (x + SPRITE_COORD_OFFSET) as u16);
        }
    }

    fn make_vram_chain(base: usize, n: usize) -> Vec<u8> {
        let mut v = vec![0u8; 65536];
        write_chain(&mut v, base, n);
        v
    }

    #[test]
    fn detects_sprite_at_position() {
        let vram = make_vram(0x100, 80, 100, 1, 1, 0xAB);
        let mut hasher = SpriteHasher::new();
        let new = hasher.process_vram(&vram, SAT_BASE_H40);
        assert_eq!(new, 1, "should see 1 new sprite");
        let occs = hasher.last_occurrences();
        assert_eq!(occs.len(), 1);
        assert_eq!(occs[0].screen_x, 80);
        assert_eq!(occs[0].screen_y, 100);
        assert_eq!(occs[0].w_tiles, 1);
        assert_eq!(occs[0].h_tiles, 1);
    }

    /// Fija el layout de la entrada SAT del Mega Drive (4 words) tal como la lee
    /// el hasher del buffer del fork (words LE): cada campo en sus bits exactos.
    /// Caza un corrimiento de bits/offset que el decode "feliz" no notaría.
    /// Construye una entrada con valores distintivos en TODOS los campos y
    /// verifica el decode completo.
    #[test]
    fn sat_byte_layout_decodes_all_fields() {
        let mut vram = vec![0u8; 65536];
        let tile_idx = 5u16; // sprite de 3×2 tiles desde tile 5
        let toff = tile_idx as usize * VRAM_TILE_BYTES;
        for b in &mut vram[toff..toff + VRAM_TILE_BYTES * 6] {
            *b = 0x3C;
        }

        let e = SAT_BASE_H40;
        wr16(&mut vram, e, (100i16 + SPRITE_COORD_OFFSET) as u16); // Y = 100
        // Word 1 (Genesis Plus GX): width (11:10) = 2 → w=3 ·
        // height (9:8) = 1 → h=2 · link = 0.
        wr16(&mut vram, e + 2, (2u16 << 10) | (1u16 << 8));
        // Word 2: priority (15) = 1 · palette (14:13) = 2 · hflip (11) = 1 · tile.
        wr16(
            &mut vram,
            e + 4,
            (1u16 << 15) | (2u16 << 13) | (1u16 << 11) | tile_idx,
        );
        wr16(&mut vram, e + 6, (120i16 + SPRITE_COORD_OFFSET) as u16); // X = 120

        let mut h = SpriteHasher::new();
        assert_eq!(h.process_vram(&vram, SAT_BASE_H40), 1);
        let o = &h.last_occurrences()[0];
        assert_eq!(o.screen_x, 120, "X (word 3, offset -128)");
        assert_eq!(o.screen_y, 100, "Y (word 0, offset -128)");
        assert_eq!(o.w_tiles, 3, "width  = word1[11:10] + 1");
        assert_eq!(o.h_tiles, 2, "height = word1[9:8] + 1");
        assert_eq!(o.palette, 2, "palette = word2[14:13]");
        assert_eq!(o.priority, 1, "priority = word2[15]");
        assert_eq!(o.hflip, 1, "hflip = word2[11]");
        assert_eq!(o.vflip, 0, "vflip = word2[12]");
    }

    /// Espejo por VDP-hflip = MISMOS tiles → MISMO hash (flip-invariante). La
    /// identidad de pose y los arreglos espejados del matching dependen
    /// de esto; la versión previa hasheaba la APARIENCIA (con flips aplicados) y
    /// cada cara producía otro hash. El patrón es asimétrico a propósito: si el
    /// flip volviera a mezclarse en el hash, el test falla.
    #[test]
    fn same_tiles_flipped_same_hash() {
        let mut vram = vec![0u8; 65536];
        let tile_idx = 0x100usize;
        let toff = tile_idx * VRAM_TILE_BYTES;
        for (i, b) in vram[toff..toff + VRAM_TILE_BYTES].iter_mut().enumerate() {
            *b = (i as u8).wrapping_mul(37).wrapping_add(1); // asimétrico h y v
        }
        let e = SAT_BASE_H40;
        wr16(&mut vram, e, (50i16 + SPRITE_COORD_OFFSET) as u16); // cara original
        wr16(&mut vram, e + 2, 0);
        wr16(&mut vram, e + 4, tile_idx as u16);
        wr16(&mut vram, e + 6, (60i16 + SPRITE_COORD_OFFSET) as u16);
        let e2 = e + SAT_ENTRY_SIZE; // espejo h+v
        wr16(&mut vram, e2, (50i16 + SPRITE_COORD_OFFSET) as u16);
        wr16(&mut vram, e2 + 2, 0);
        wr16(
            &mut vram,
            e2 + 4,
            (1u16 << 12) | (1u16 << 11) | tile_idx as u16,
        );
        wr16(&mut vram, e2 + 6, (120i16 + SPRITE_COORD_OFFSET) as u16);

        let mut h = SpriteHasher::new();
        assert_eq!(
            h.process_vram(&vram, SAT_BASE_H40),
            1,
            "misma identidad → 1 solo hash nuevo en el catálogo"
        );
        let occs = h.last_occurrences();
        assert_eq!(occs.len(), 2);
        assert_eq!(
            occs[0].hash, occs[1].hash,
            "la cara espejada comparte hash con la original"
        );
        assert_eq!(occs[1].hflip, 1, "la orientación viaja en la occurrence");
        assert_eq!(occs[1].vflip, 1);
    }

    #[test]
    fn same_sprite_different_position_same_hash() {
        let vram1 = make_vram(0x100, 50, 50, 1, 1, 0xCC);
        let vram2 = make_vram(0x100, 150, 200, 1, 1, 0xCC);
        let mut h = SpriteHasher::new();
        h.process_vram(&vram1, SAT_BASE_H40);
        let hash1 = h.last_occurrences()[0].hash;
        h.process_vram(&vram2, SAT_BASE_H40);
        let hash2 = h.last_occurrences()[0].hash;
        assert_eq!(
            hash1, hash2,
            "same pattern at different position must hash identically"
        );
        assert_eq!(
            h.unique_sprite_count(),
            1,
            "should still be 1 unique sprite"
        );
    }

    #[test]
    fn different_pattern_different_hash() {
        let vram1 = make_vram(0x100, 50, 50, 1, 1, 0xAA);
        let vram2 = make_vram(0x100, 50, 50, 1, 1, 0xBB);
        let mut h1 = SpriteHasher::new();
        let mut h2 = SpriteHasher::new();
        h1.process_vram(&vram1, SAT_BASE_H40);
        h2.process_vram(&vram2, SAT_BASE_H40);
        assert_ne!(
            h1.last_occurrences()[0].hash,
            h2.last_occurrences()[0].hash,
            "different patterns must have different hashes"
        );
    }

    #[test]
    fn sprite_substitutor_resolves() {
        let vram = make_vram(0x100, 80, 80, 1, 1, 0xDE);
        let mut hasher = SpriteHasher::new();
        hasher.process_vram(&vram, SAT_BASE_H40);
        let hash = hasher.last_occurrences()[0].hash;

        let mut sub = SpriteSubstitutor::new();
        sub.add_override(hash, "hd/sprites/sonic.png".into());
        let result = sub.resolve(hasher.last_occurrences());
        assert_eq!(result.len(), 1);
        assert_eq!(result[0].asset_path, "hd/sprites/sonic.png");
        assert_eq!(result[0].screen_x, 80);
        assert_eq!(result[0].screen_y, 80);
    }

    #[test]
    fn sprite_substitutor_palette_variants() {
        // CU-AN-10: comodín (cualquier paleta) + variante por paleta. Prioridad:
        // override > (hash,paleta) > comodín. Sin comodín y sin variante de esa
        // paleta → no sustituye.
        let mk = |hash: u64, palette: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: 10,
            screen_y: 20,
            link: 0,
            palette,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let mut sub = SpriteSubstitutor::new();
        sub.parse_toml(concat!(
            "[[sub]]\nhash = \"0x00000000000000aa\"\nasset = \"wild.png\"\n\n",
            "[[sub]]\nhash = \"0x00000000000000aa\"\nasset = \"p1.png\"\npalette = 1\n\n",
            "[[sub]]\nhash = \"0x00000000000000bb\"\nasset = \"onlyp2.png\"\npalette = 2\n",
        ));
        // hash aa, paleta 1 → la variante gana sobre el comodín
        assert_eq!(sub.resolve(&[mk(0xaa, 1)])[0].asset_path, "p1.png");
        // hash aa, paleta 0 → cae al comodín
        assert_eq!(sub.resolve(&[mk(0xaa, 0)])[0].asset_path, "wild.png");
        // hash bb, paleta 2 → variante; paleta 0 → sin sub (no hay comodín)
        assert_eq!(sub.resolve(&[mk(0xbb, 2)])[0].asset_path, "onlyp2.png");
        assert_eq!(sub.resolve(&[mk(0xbb, 0)]).len(), 0);
    }

    #[test]
    fn sprite_substitutor_carries_ref_rgb() {
        //  la ref cromática E1 viaja por los TRES caminos del canal
        // per-sprite — [[sub]] comodín, [[sub]] con paleta, y override en vivo.
        let mk = |hash: u64, palette: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: 10,
            screen_y: 20,
            link: 0,
            palette,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let mut sub = SpriteSubstitutor::new();
        sub.parse_toml(concat!(
            "[[sub]]\nhash = \"0x00000000000000aa\"\nasset = \"wild.png\"\nref = \"165,121,92\"\n\n",
            "[[sub]]\nhash = \"0x00000000000000aa\"\nasset = \"p1.png\"\npalette = 1\nref = \"40,80,120\"\n\n",
            "[[sub]]\nhash = \"0x00000000000000bb\"\nasset = \"noref.png\"\n",
        ));
        // Comodín con ref y variante por paleta con SU ref.
        assert_eq!(sub.resolve(&[mk(0xaa, 0)])[0].ref_rgb, [165, 121, 92]);
        assert_eq!(sub.resolve(&[mk(0xaa, 1)])[0].ref_rgb, [40, 80, 120]);
        // Sin campo ref → [0,0,0] (peak-hold gris legacy).
        assert_eq!(sub.resolve(&[mk(0xbb, 3)])[0].ref_rgb, [0, 0, 0]);
        // Override en vivo con ref gana y la transporta.
        sub.add_override_ref(0xbb, "live.png".into(), [10, 20, 30]);
        let r = sub.resolve(&[mk(0xbb, 3)]);
        assert_eq!(r[0].asset_path, "live.png");
        assert_eq!(r[0].ref_rgb, [10, 20, 30]);
        // Override legacy (sin ref) → [0,0,0].
        sub.add_override(0xaa, "legacy.png".into());
        assert_eq!(sub.resolve(&[mk(0xaa, 0)])[0].ref_rgb, [0, 0, 0]);
    }

    #[test]
    fn pose_set_substitutor_matches_full_set_and_claims() {
        // CU-AN multi-sprite: una pose = set de hashes; sólo sustituye cuando TODOS
        // están presentes, en el bbox, reclamando los miembros. Frame distinto (set
        // distinto) → no matchea esta pose (cada keyframe tiene su propia firma).
        let mk = |hash: u64, x: i16, y: i16| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 2,
            h_tiles: 2,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: 0,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let mut sub = PoseSetSubstitutor::new();
        sub.parse_toml("[[pose]]\nhashes = [\"0xaa\", \"0xbb\"]\nasset = \"pose.png\"\n");
        // Ambos presentes → 1 sub en el bbox + ambos reclamados.
        let occs = vec![mk(0xaa, 10, 20), mk(0xbb, 26, 20)];
        let mut claimed = vec![false; occs.len()];
        let subs = sub.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "pose.png");
        assert_eq!(subs[0].screen_x, 10);
        assert!(claimed[0] && claimed[1]);
        // Sólo uno presente → no matchea (pose incompleta).
        let occs2 = vec![mk(0xaa, 10, 20)];
        let mut c2 = vec![false];
        assert_eq!(sub.resolve(&occs2, &mut c2).len(), 0);
    }

    #[test]
    fn pose_set_live_override_resolves_and_wins_over_catalog() {
        // Preview de Animar: una pose-override EN VIVO (sin pack) se resuelve como
        // pose-set (UN HD sobre el bbox combinado, reclama miembros) y tiene
        // prioridad sobre el catálogo del pack. clear_overrides no toca el catálogo.
        let mk = |hash: u64, x: i16, y: i16| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 2,
            h_tiles: 2,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: 0,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let mut sub = PoseSetSubstitutor::new();
        // Catálogo del pack: la misma firma apunta a otro asset.
        sub.parse_toml("[[pose]]\nhashes = [\"0xaa\", \"0xbb\"]\nasset = \"pack.png\"\n");
        // Override en vivo (multi-sprite): gana y cubre el bbox combinado (10..42).
        sub.add_override(vec![0xaa, 0xbb], None, 0, 0, "live.png".to_string());
        assert_eq!(sub.override_len(), 1);
        let occs = vec![mk(0xaa, 10, 20), mk(0xbb, 34, 20)];
        let mut claimed = vec![false; occs.len()];
        let subs = sub.resolve(&occs, &mut claimed);
        // Un solo sub (el override reclama ambos; el catálogo ya no los ve).
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "live.png"); // prioridad sobre el pack
        assert_eq!(subs[0].screen_x, 10); // bbox combinado
        assert_eq!(subs[0].w_tiles, ((34 + 16 - 10) / 8) as u8);
        assert!(claimed[0] && claimed[1]); // ambos miembros reclamados
        // Al limpiar el override, el catálogo del pack vuelve a resolver.
        sub.clear_overrides();
        let mut c2 = vec![false; occs.len()];
        let subs2 = sub.resolve(&occs, &mut c2);
        assert_eq!(subs2.len(), 1);
        assert_eq!(subs2[0].asset_path, "pack.png");
    }

    #[test]
    fn pose_set_instanced_override_matches_exact_offsets_only() {
        // Preview instanciado (rel): la pose sólo matchea cuando los miembros están
        // en los offsets relativos EXACTOS de la captura (bbox 1:1). Si los sprites
        // derivan (plumas que flotan), NO matchea → el original queda intacto (nada
        // de snapshots estirados sobre un bbox unión deforme).
        let mk = |hash: u64, x: i16, y: i16| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: 0,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let mut sub = PoseSetSubstitutor::new();
        // Pose de 2 miembros: 0xbb a (16,0) del origen de 0xaa.
        sub.add_override(
            vec![0xaa, 0xbb],
            Some(vec![(0, 0), (16, 0)]),
            0,
            0,
            "pose.png".to_string(),
        );
        // Instancia exacta en (100,50) → 1 sub, bbox = captura (24x8).
        let occs = vec![mk(0xaa, 100, 50), mk(0xbb, 116, 50)];
        let mut c = vec![false; 2];
        let subs = sub.resolve(&occs, &mut c);
        assert_eq!(subs.len(), 1);
        assert_eq!((subs[0].screen_x, subs[0].screen_y), (100, 50));
        assert_eq!((subs[0].w_tiles, subs[0].h_tiles), (3, 1)); // 24px = 3 tiles
        assert!(c[0] && c[1]);
        // Miembros DERIVADOS (0xbb se movió) → NO matchea, nada reclamado.
        let occs2 = vec![mk(0xaa, 100, 50), mk(0xbb, 130, 70)];
        let mut c2 = vec![false; 2];
        assert_eq!(sub.resolve(&occs2, &mut c2).len(), 0);
        assert!(!c2[0] && !c2[1]);
        // DOS instancias completas → 2 subs (una por instancia).
        let occs3 = vec![
            mk(0xaa, 10, 10),
            mk(0xbb, 26, 10),
            mk(0xaa, 200, 90),
            mk(0xbb, 216, 90),
        ];
        let mut c3 = vec![false; 4];
        let subs3 = sub.resolve(&occs3, &mut c3);
        assert_eq!(subs3.len(), 2);
    }

    #[test]
    fn pose_set_legacy_bbox_guard_rejects_scattered_giant() {
        // Pose LEGACY (sin rel) de 2 hashes, capturada en un bbox chico (max 24x16).
        // Si sus hashes aparecen DISPERSOS (pose mal mapeada), el bbox unión es enorme
        // → el guard rechaza el match (no se estira el snapshot a un gigante).
        let mk = |hash: u64, x: i16, y: i16| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: 0,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let mut sub = PoseSetSubstitutor::new();
        sub.add_override(vec![0xaa, 0xbb], None, 24, 16, "pose.png".to_string());
        // JUNTOS (dentro de ~2× el bbox) → matchea.
        let near = vec![mk(0xaa, 100, 50), mk(0xbb, 108, 50)];
        let mut c1 = vec![false; 2];
        assert_eq!(sub.resolve(&near, &mut c1).len(), 1);
        // DISPERSOS (bbox unión gigante) → NO matchea, nada reclamado.
        let far = vec![mk(0xaa, 100, 50), mk(0xbb, 280, 200)];
        let mut c2 = vec![false; 2];
        assert_eq!(sub.resolve(&far, &mut c2).len(), 0);
        assert!(!c2[0] && !c2[1]);
    }

    #[test]
    fn sprite_sub_carries_anchor_palette() {
        // E1 (fundido): el sub lleva la paleta del MIEMBRO ancla, para que el
        // motor no adivine con "primera occ del bbox" — un ajeno solapado
        // (Tyris montada, paleta 0, dentro del bbox del Dragón paleta 2) daba
        // la paleta equivocada y el flash nunca modulaba el HD (f1478).
        let mk = |hash: u64, x: i16, y: i16, pal: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: pal,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        // Pose INSTANCIADA: el ajeno (paleta 0) va primero en el orden de occs
        // y su centro cae dentro del bbox de la pose (miembros paleta 2).
        let mut sub = PoseSetSubstitutor::new();
        sub.add_override(
            vec![0xaa, 0xbb],
            Some(vec![(0, 0), (16, 0)]),
            0,
            0,
            "pose.png".to_string(),
        );
        let occs = vec![
            mk(0x99, 104, 50, 0),
            mk(0xaa, 100, 50, 2),
            mk(0xbb, 116, 50, 2),
        ];
        let mut c = vec![false; 3];
        let subs = sub.resolve(&occs, &mut c);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].palette, 2);
        // Pose LEGACY (sin rel): ancla = primer miembro presente.
        let mut leg = PoseSetSubstitutor::new();
        leg.add_override(vec![0xcc], None, 0, 0, "l.png".to_string());
        let occs2 = vec![mk(0xcc, 10, 10, 3)];
        let mut c2 = vec![false; 1];
        let s2 = leg.resolve(&occs2, &mut c2);
        assert_eq!(s2.len(), 1);
        assert_eq!(s2[0].palette, 3);
        // Per-sprite: la paleta de SU occ.
        let mut ps = SpriteSubstitutor::new();
        ps.add_override(0xdd, "d.png".to_string());
        let s3 = ps.resolve(&[mk(0xdd, 5, 5, 1)]);
        assert_eq!(s3.len(), 1);
        assert_eq!(s3[0].palette, 1);
    }

    #[test]
    fn pose_pack_toml_carries_full_model() {
        // El pack de Entregar transporta el modelo COMPLETO de pose: rel/dims
        // (matching instanciado), guard, flip (cara del asset), ref (tinte E1)
        // y candidatos por variante — paridad con el canal en vivo del Lab.
        let mk = |hash: u64, x: i16, y: i16, pal: u8, hf: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: pal,
            priority: 0,
            slot: 0,
            hflip: hf,
            vflip: 0,
        };
        let mut sub = PoseSetSubstitutor::new();
        sub.parse_toml(concat!(
            "[[pose]]\n",
            "hashes = [\"0xaa\", \"0xbb\"]\n",
            "rel = \"0,0|16,0\"\n",
            "dims = \"8,8|8,8\"\n",
            "max_w = 24\nmax_h = 8\n",
            "flip = \"h\"\n",
            "ref = \"165,121,92\"\n",
            "asset = \"base.png\"\n",
            "[[pose.variant]]\n",
            "palette = 1\nhflip = -1\nvflip = -1\n",
            "asset = \"p1.png\"\n\n",
            // Entrada LEGACY (pack viejo): hashes + asset, sin nada más.
            "[[pose]]\nhashes = [\"0xcc\"]\nasset = \"old.png\"\n"
        ));
        assert_eq!(sub.catalog_len(), 2);
        // Instancia exacta (arreglo capturado, ancla paleta 1) → gana el
        // candidato de paleta 1 (exacto en paleta, flips -1 = cualquiera).
        let occs = vec![mk(0xaa, 100, 50, 1, 0), mk(0xbb, 116, 50, 1, 0)];
        let mut c = vec![false; 2];
        let subs = sub.resolve(&occs, &mut c);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "p1.png");
        assert_eq!(subs[0].palette, 1);
        assert_eq!(subs[0].ref_rgb, [165, 121, 92]);
        assert_eq!(subs[0].synth_pal, 0xFF); // paleta matcheó → sin tono
        // Miembros DERIVADOS → el rel del pack activa el matching instanciado
        // (el legacy por set habría matcheado igual → sería un gigante).
        let far = vec![mk(0xaa, 100, 50, 1, 0), mk(0xbb, 180, 90, 1, 0)];
        let mut c2 = vec![false; 2];
        assert_eq!(sub.resolve(&far, &mut c2).len(), 0);
        // Legacy del mismo pack: sigue resolviendo por set.
        let leg = vec![mk(0xcc, 10, 10, 2, 0)];
        let mut c3 = vec![false; 1];
        let s3 = sub.resolve(&leg, &mut c3);
        assert_eq!(s3.len(), 1);
        assert_eq!(s3[0].asset_path, "old.png");
        assert_eq!(s3[0].ref_rgb, [0, 0, 0]); // sin ref → peak-hold gris
    }

    #[test]
    fn pose_sub_reports_synthesis_and_ref() {
        //  cuando el candidato elegido NO cubre la variante observada, el
        // sub reporta la síntesis pendiente — synth_pal (paleta AUTORADA del
        // candidato, para el tinte) y mirror (flips a aplicar) — y lleva la
        // referencia autorada ref_rgb. Antes los flags se descartaban.
        let mk = |hash: u64, x: i16, y: i16, pal: u8, hf: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: pal,
            priority: 0,
            slot: 0,
            hflip: hf,
            vflip: 0,
        };
        let mut sub = PoseSetSubstitutor::new();
        // Único candidato: paleta 1, cara base. Observado: paleta 2, hflip → se
        // sintetizan TONO (synth_pal=1) y espejo H (mirror bit0).
        sub.add_override_variants(
            vec![0xaa],
            Some(vec![(0, 0)]),
            None,
            None,
            0,
            0,
            0,
            [120, 90, 60],
            [[0; 3]; 4],
            "default.png".to_string(),
            String::new(),
            vec![
                (
                    VariantKey {
                        palette: 1,
                        hflip: 0,
                        vflip: 0,
                        ..Default::default()
                    },
                    "cand.png".to_string(),
                )
                    .into(),
            ],
        );
        let occs = vec![mk(0xaa, 50, 50, 2, 1)];
        let mut c = vec![false; 1];
        let subs = sub.resolve(&occs, &mut c);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "cand.png");
        assert_eq!(subs[0].synth_pal, 1);
        assert_eq!(subs[0].mirror, 1); // espejo H sintetizado
        assert_eq!(subs[0].ref_rgb, [120, 90, 60]); // referencia autorada
        // Candidato EXACTO (paleta 2, hflip 1) → sin síntesis.
        let mut ex = PoseSetSubstitutor::new();
        ex.add_override_variants(
            vec![0xbb],
            Some(vec![(0, 0)]),
            None,
            None,
            0,
            0,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            "default.png".to_string(),
            String::new(),
            vec![
                (
                    VariantKey {
                        palette: 2,
                        hflip: 1,
                        vflip: 0,
                        ..Default::default()
                    },
                    "exact.png".to_string(),
                )
                    .into(),
            ],
        );
        let occs2 = vec![mk(0xbb, 50, 50, 2, 1)];
        let mut c2 = vec![false; 1];
        let s2 = ex.resolve(&occs2, &mut c2);
        assert_eq!(s2[0].asset_path, "exact.png");
        assert_eq!(s2[0].synth_pal, 0xFF);
        assert_eq!(s2[0].mirror, 0);
    }

    /// Spec 018, DT-1: a variant is drawn in its own colour, so its tint is
    /// measured against its palette. Without one, the pose's, as before.
    #[test]
    fn variant_carries_its_own_tint_reference() {
        let mk = |hash: u64, x: i16, pal: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: x,
            screen_y: 50,
            link: 0,
            palette: pal,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let pack = |variant: &str| {
            let mut s = PoseSetSubstitutor::new();
            s.parse_toml(&format!(
                "[[pose]]\nhashes = [\"0xaa\", \"0xbb\"]\nrel = \"0,0|16,0\"\n\
                 dims = \"8,8|8,8\"\nref = \"10,20,30\"\nrefs = \"1:1,2,3|3:7,8,9\"\n\
                 asset = \"base.png\"\n\
                 [[pose.variant]]\nasset = \"base.png\"\n\
                 [[pose.variant]]\npalette = 1\n{variant}asset = \"red.png\"\n"
            ));
            s
        };
        let run = |s: &PoseSetSubstitutor, a: u8, b: u8| {
            let occs = [mk(0xaa, 100, a), mk(0xbb, 116, b)];
            s.resolve(&occs, &mut [false; 2])
        };
        let own = pack("ref = \"200,40,40\"\n");
        // One palette: one quad, with the reference of the variant.
        let s = run(&own, 1, 1);
        assert_eq!(
            (s[0].asset_path.as_str(), s[0].ref_rgb),
            ("red.png", [200, 40, 40])
        );
        // The base keeps the one of the pose.
        let s = run(&own, 0, 0);
        assert_eq!(
            (s[0].asset_path.as_str(), s[0].ref_rgb),
            ("base.png", [10, 20, 30])
        );
        // A quad per line: only the anchor's line is the variant's palette.
        let s = run(&own, 1, 3);
        assert_eq!(s.len(), 2);
        assert_eq!((s[0].palette, s[0].ref_rgb), (1, [200, 40, 40]));
        assert_eq!((s[1].palette, s[1].ref_rgb), (3, [7, 8, 9]));
        // A pack from before resolves as it did.
        let old = run(&pack(""), 1, 1);
        assert_eq!(
            (old[0].asset_path.as_str(), old[0].ref_rgb),
            ("red.png", [10, 20, 30])
        );

        // Another palette approximated from the variant: against its reference
        // too, which follows the fades; the ratio of two live lines does not.
        let only = |ref_rgb: [u8; 3]| {
            let mut s = PoseSetSubstitutor::new();
            s.add_override_variants(
                vec![0xaa],
                Some(vec![(0, 0)]),
                None,
                None,
                0,
                0,
                0,
                [10, 20, 30],
                [[0; 3]; 4],
                "base.png".into(),
                String::new(),
                vec![PoseCandidate {
                    key: VariantKey {
                        palette: 1,
                        ..Default::default()
                    },
                    asset: "red.png".into(),
                    ref_rgb,
                    ..Default::default()
                }],
            );
            let r = s.resolve(&[mk(0xaa, 100, 2)], &mut [false; 1]);
            (r[0].synth_pal, r[0].ref_rgb)
        };
        assert_eq!(only([200, 40, 40]), (0xFF, [200, 40, 40]));
        assert_eq!(only([0; 3]), (1, [10, 20, 30]));
    }

    #[test]
    fn nearest_variant_matches_palette_synthesizes_flip() {
        // Paso 2: la PALETA se matchea, el FLIP se sintetiza. Espeja el oráculo
        // C++ lab_pose_variant_tests.
        let vk = |p: i8, h: i8, v: i8| VariantKey {
            palette: p,
            hflip: h,
            vflip: v,
            ..Default::default()
        };
        // flip+paleta, dos candidatos → gana el de la paleta, se sintetiza el flip.
        let r = resolve_nearest_variant(vk(2, 1, 0), &[vk(2, 0, 0), vk(1, 1, 0)]);
        assert_eq!(r.index, 0);
        assert!(r.apply_hflip && !r.palette_synth && !r.exact);
        // único con flip pero no paleta → cambio de tono (palette_synth).
        let r = resolve_nearest_variant(vk(2, 1, 0), &[vk(1, 1, 0)]);
        assert_eq!(r.index, 0);
        assert!(r.palette_synth && !r.apply_hflip);
        // ESCALERA de especificidad: la variante EXACTA gana al base comodín
        // aunque el base vaya primero (antes empataban en 0 y el base tapaba
        // todas las variantes — nunca se elegían).
        let r = resolve_nearest_variant(vk(2, 1, 0), &[vk(-1, -1, -1), vk(2, 1, 0)]);
        assert_eq!(r.index, 1);
        assert!(r.exact);
        // Paleta equivocada: el base comodín gana a la síntesis (se dibuja el
        // base tal cual + tinte ref — no arte de otra paleta tintado).
        let r = resolve_nearest_variant(vk(3, 0, 0), &[vk(-1, -1, -1), vk(1, 0, 0)]);
        assert_eq!(r.index, 0);
        assert!(!r.palette_synth && !r.apply_hflip);
        // exacto → sin síntesis.
        let r = resolve_nearest_variant(vk(3, 0, 0), &[vk(1, 0, 0), vk(3, 0, 0)]);
        assert_eq!(r.index, 1);
        assert!(r.exact);
        // -1 = cualquiera cubre el target sin sintetizar.
        let r = resolve_nearest_variant(vk(2, 1, 1), &[vk(-1, -1, -1)]);
        assert!(r.index == 0 && r.exact);
        // sin candidatos → -1.
        assert_eq!(resolve_nearest_variant(vk(0, 0, 0), &[]).index, -1);
    }

    #[test]
    fn pose_set_candidate_picks_asset_by_observed_palette() {
        // Integración: una pose instanciada con DOS candidatos por paleta. La
        // variante OBSERVADA del ancla elige el asset. Sin candidatos → el default.
        let mk = |hash: u64, x: i16, y: i16, pal: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 1,
            h_tiles: 1,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: pal,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        };
        let vk = |p: i8| VariantKey {
            palette: p,
            hflip: -1,
            vflip: -1,
            ..Default::default()
        };
        let mut sub = PoseSetSubstitutor::new();
        sub.add_override_variants(
            vec![0xaa],
            Some(vec![(0, 0)]),
            None,
            None,
            0,
            0,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            "default.png".to_string(),
            String::new(),
            vec![
                (vk(1), "p1.png".to_string()).into(),
                (vk(2), "p2.png".to_string()).into(),
            ],
        );
        // Occurrence con paleta 2 → candidato p2.png.
        let occ2 = vec![mk(0xaa, 40, 40, 2)];
        let mut c = vec![false; 1];
        let s = sub.resolve(&occ2, &mut c);
        assert_eq!(s.len(), 1);
        assert_eq!(s[0].asset_path, "p2.png");
        // Occurrence con paleta 1 → candidato p1.png.
        let occ1 = vec![mk(0xaa, 40, 40, 1)];
        let mut c = vec![false; 1];
        assert_eq!(sub.resolve(&occ1, &mut c)[0].asset_path, "p1.png");
        // Paleta 3 (sin candidato que matchee) → gana el de menor costo/índice;
        // ambos son mismatch de paleta (costo 100) → el primero: p1.png.
        let occ3 = vec![mk(0xaa, 40, 40, 3)];
        let mut c = vec![false; 1];
        assert_eq!(sub.resolve(&occ3, &mut c)[0].asset_path, "p1.png");
    }

    #[test]
    fn pose_set_instanced_matches_mirrored_facing() {
        // Flip-aware: una pose captada mirando a la derecha (rel [(0,0),
        // (16,0)]) también matchea la instancia ESPEJADA (mirando a la izquierda),
        // porque la dirección es un estado de la misma pose, no una pose nueva.
        let mk = |hash: u64, x: i16, y: i16, hf: u8| SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: 2,
            h_tiles: 2,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: 0,
            priority: 0,
            slot: 0,
            hflip: hf,
            vflip: 0,
        };
        let mut sub = PoseSetSubstitutor::new();
        sub.add_override(
            vec![0xaa, 0xbb],
            Some(vec![(0, 0), (16, 0)]),
            0,
            0,
            "pose.png".to_string(),
        );
        // Cara derecha (arreglo capturado): 0xaa a la izq, 0xbb a la der.
        let right = vec![mk(0xaa, 100, 50, 0), mk(0xbb, 116, 50, 0)];
        let mut c = vec![false; 2];
        assert_eq!(sub.resolve(&right, &mut c).len(), 1);
        // Cara izquierda (ESPEJO H): 0xbb a la izq, 0xaa a la der, con hflip=1.
        let left = vec![mk(0xbb, 100, 50, 1), mk(0xaa, 116, 50, 1)];
        let mut c2 = vec![false; 2];
        let subs = sub.resolve(&left, &mut c2);
        assert_eq!(
            subs.len(),
            1,
            "la instancia espejada H matchea la misma pose"
        );
        assert_eq!(subs[0].screen_x, 100);
        assert!(c2[0] && c2[1]);
        // Arreglo que NO es ni el capturado ni ningún espejo → no matchea.
        let broken_input = vec![mk(0xaa, 100, 50, 0), mk(0xbb, 140, 80, 0)];
        let mut c3 = vec![false; 2];
        assert_eq!(sub.resolve(&broken_input, &mut c3).len(), 0);

        // Espejo VERTICAL: pose vertical (rel [(0,0),(0,16)]) matchea la instancia
        // con los miembros invertidos en Y.
        let mut subv = PoseSetSubstitutor::new();
        subv.add_override(
            vec![0xaa, 0xbb],
            Some(vec![(0, 0), (0, 16)]),
            0,
            0,
            "v.png".to_string(),
        );
        // Capturado: 0xaa arriba, 0xbb abajo.
        let top = vec![mk(0xaa, 50, 100, 0), mk(0xbb, 50, 116, 0)];
        let mut cv = vec![false; 2];
        assert_eq!(subv.resolve(&top, &mut cv).len(), 1);
        // Espejo V: 0xbb arriba, 0xaa abajo (vflip=... da igual, matchea por posición).
        let invertido = vec![mk(0xbb, 50, 100, 0), mk(0xaa, 50, 116, 0)];
        let mut cv2 = vec![false; 2];
        assert_eq!(
            subv.resolve(&invertido, &mut cv2).len(),
            1,
            "la instancia espejada V matchea la misma pose"
        );
    }

    #[test]
    fn tween_player_plays_then_holds() {
        // In-betweens v2: al cambiar la POSE (pose_key distinto) hacia un target
        // con tween, reproduce B1,B2 por TWEEN_TICKS cada uno DENTRO del hold de
        // B y después sostiene B. Shape v1 del pack (sin from) = comodín.
        let (ka, kb) = (pose_key_of(&[0xA]), pose_key_of(&[0xB]));
        let mut p = TweenPlayer::new();
        p.parse_toml("[[tween]]\ntarget = \"B.png\"\nframes = [\"B1.png\", \"B2.png\"]\n");
        p.begin_frame();
        assert_eq!(p.resolve("A.png", ka, 100, 100), "A.png");
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 102, 100), "B1.png");
        for _ in 0..(TWEEN_TICKS - 1) {
            p.begin_frame();
            assert_eq!(p.resolve("B.png", kb, 102, 100), "B1.png");
        }
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 102, 100), "B2.png");
        for _ in 0..(TWEEN_TICKS - 1) {
            p.begin_frame();
            assert_eq!(p.resolve("B.png", kb, 102, 100), "B2.png");
        }
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 102, 100), "B.png");
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 102, 100), "B.png");
    }

    #[test]
    fn tween_pair_exact_beats_wildcard() {
        // Escalera: el par exacto (from=A) gana sobre el comodín del mismo target.
        let (ka, kb) = (pose_key_of(&[0xA]), pose_key_of(&[0xB]));
        let mut p = TweenPlayer::new();
        p.parse_toml(concat!(
            "[[tween]]\ntarget = \"B.png\"\nfrom = \"A.png\"\nframes = [\"AB.png\"]\n",
            "[[tween]]\ntarget = \"B.png\"\nframes = [\"any.png\"]\n"
        ));
        p.begin_frame();
        assert_eq!(p.resolve("A.png", ka, 10, 10), "A.png");
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 10, 10), "AB.png");
        // Desde OTRO origen (C) cae al comodín.
        let (kc, kb2) = (pose_key_of(&[0xC]), pose_key_of(&[0xB]));
        let mut q = TweenPlayer::new();
        q.parse_toml(concat!(
            "[[tween]]\ntarget = \"B.png\"\nfrom = \"A.png\"\nframes = [\"AB.png\"]\n",
            "[[tween]]\ntarget = \"B.png\"\nframes = [\"any.png\"]\n"
        ));
        q.begin_frame();
        assert_eq!(q.resolve("C.png", kc, 10, 10), "C.png");
        q.begin_frame();
        assert_eq!(q.resolve("B.png", kb2, 10, 10), "any.png");
    }

    #[test]
    fn tween_same_pose_key_never_fires() {
        // Anti-falso-positivo: un cambio de ASSET dentro de la MISMA pose (flash
        // de paleta que elige otro candidato) NO dispara la transición.
        let kb = pose_key_of(&[0xB]);
        let mut p = TweenPlayer::new();
        p.parse_toml("[[tween]]\ntarget = \"B_rojo.png\"\nframes = [\"ib.png\"]\n");
        p.begin_frame();
        assert_eq!(p.resolve("B_azul.png", kb, 10, 10), "B_azul.png");
        p.begin_frame();
        assert_eq!(p.resolve("B_rojo.png", kb, 10, 10), "B_rojo.png");
    }

    #[test]
    fn tween_two_instances_independent() {
        // Dos personajes lejos uno del otro: tracks separados, tweens propios.
        let (ka, kb) = (pose_key_of(&[0xA]), pose_key_of(&[0xB]));
        let mut p = TweenPlayer::new();
        p.parse_toml("[[tween]]\ntarget = \"B.png\"\nframes = [\"B1.png\", \"B2.png\"]\n");
        p.begin_frame();
        assert_eq!(p.resolve("A.png", ka, 50, 100), "A.png"); // instancia 1
        assert_eq!(p.resolve("A.png", ka, 250, 100), "A.png"); // instancia 2
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 52, 100), "B1.png"); // 1 transiciona
        assert_eq!(p.resolve("A.png", ka, 250, 100), "A.png"); // 2 sigue en A
        for _ in 0..TWEEN_TICKS {
            p.begin_frame();
            assert_eq!(p.resolve("A.png", ka, 250, 100), "A.png");
        }
        // La instancia 2 recién ahora cambia: su tween arranca desde el dibujo 0
        // aunque el de la instancia 1 ya avanzó.
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 252, 100), "B1.png");
    }

    #[test]
    fn tween_interrupted_uses_previous_target() {
        // El juego corta a mitad de tween (B→C antes de terminar los intermedios
        // de B): el `from` del próximo lookup es el TARGET anterior (B.png),
        // nunca el intermedio en curso.
        let (ka, kb, kc) = (
            pose_key_of(&[0xA]),
            pose_key_of(&[0xB]),
            pose_key_of(&[0xC]),
        );
        let mut p = TweenPlayer::new();
        p.parse_toml(concat!(
            "[[tween]]\ntarget = \"B.png\"\nframes = [\"B1.png\", \"B2.png\"]\n",
            "[[tween]]\ntarget = \"C.png\"\nfrom = \"B.png\"\nframes = [\"BC.png\"]\n"
        ));
        p.begin_frame();
        assert_eq!(p.resolve("A.png", ka, 10, 10), "A.png");
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 10, 10), "B1.png");
        // Interrupción: cambia a C con el tween de B a mitad → par (B→C).
        p.begin_frame();
        assert_eq!(p.resolve("C.png", kc, 10, 10), "BC.png");
    }

    #[test]
    fn tween_track_expires_after_ttl() {
        // Instancia fuera de pantalla más de TRACK_TTL frames → track nuevo al
        // volver: sin `from`, la reaparición no dispara transición.
        let (ka, kb) = (pose_key_of(&[0xA]), pose_key_of(&[0xB]));
        let mut p = TweenPlayer::new();
        p.parse_toml("[[tween]]\ntarget = \"B.png\"\nframes = [\"B1.png\"]\n");
        p.begin_frame();
        assert_eq!(p.resolve("A.png", ka, 10, 10), "A.png");
        for _ in 0..(TRACK_TTL + 2) {
            p.begin_frame();
        } // desaparece
        p.begin_frame();
        assert_eq!(
            p.resolve("B.png", kb, 10, 10),
            "B.png",
            "track expirado: reaparecer no es una transición"
        );
    }

    #[test]
    fn tween_v2_ticks_and_overrides() {
        // ticks custom del pack v2 + overrides en vivo con prioridad.
        let (ka, kb) = (pose_key_of(&[0xA]), pose_key_of(&[0xB]));
        let mut p = TweenPlayer::new();
        p.parse_toml("[[tween]]\ntarget = \"B.png\"\nframes = [\"pk.png\"]\nticks = 1\n");
        p.set_override(None, "B.png", vec!["live.png".into()], 1);
        p.begin_frame();
        assert_eq!(p.resolve("A.png", ka, 10, 10), "A.png");
        p.begin_frame();
        assert_eq!(
            p.resolve("B.png", kb, 10, 10),
            "live.png",
            "el override vivo pisa el pack"
        );
        p.clear_overrides();
        p.clear_state();
        p.begin_frame();
        assert_eq!(p.resolve("A.png", ka, 10, 10), "A.png");
        p.begin_frame();
        assert_eq!(p.resolve("B.png", kb, 10, 10), "pk.png");
        p.begin_frame();
        assert_eq!(
            p.resolve("B.png", kb, 10, 10),
            "B.png",
            "ticks=1: un frame por dibujo"
        );
    }

    #[test]
    fn animation_grouper_groups_cycling_patterns() {
        // Two alternating patterns at the same SAT slot → same group_id after warm-up.
        let vram_a = make_vram(0x100, 80, 80, 1, 1, 0xAA);
        let vram_b = make_vram(0x100, 80, 80, 1, 1, 0xBB);
        let mut h = SpriteHasher::new();

        // Drive enough frames to pass the first ANIM_RECOMPUTE_PERIOD (16) and
        // accumulate enough occurrences (>= ANIM_MIN_OCCURRENCES = 2 each).
        for i in 0..40u32 {
            if i % 2 == 0 {
                h.process_vram(&vram_a, SAT_BASE_H40);
            } else {
                h.process_vram(&vram_b, SAT_BASE_H40);
            }
        }

        // Check final group assignments.
        h.process_vram(&vram_a, SAT_BASE_H40);
        let group_a = h.last_occurrences()[0].anim_group_id;

        h.process_vram(&vram_b, SAT_BASE_H40);
        let group_b = h.last_occurrences()[0].anim_group_id;

        assert_ne!(group_a, 0, "hash A should belong to an animation group");
        assert_ne!(group_b, 0, "hash B should belong to an animation group");
        assert_eq!(
            group_a, group_b,
            "both hashes should share the same animation group_id"
        );
    }

    #[test]
    fn animation_clips_orders_cycling_poses() {
        // Same cycling setup → the grouper should surface one ordered clip. (C-S1)
        let vram_a = make_vram(0x100, 80, 80, 1, 1, 0xAA);
        let vram_b = make_vram(0x100, 80, 80, 1, 1, 0xBB);
        let mut h = SpriteHasher::new();
        for i in 0..40u32 {
            if i % 2 == 0 {
                h.process_vram(&vram_a, SAT_BASE_H40);
            } else {
                h.process_vram(&vram_b, SAT_BASE_H40);
            }
        }
        let hash_a = {
            h.process_vram(&vram_a, SAT_BASE_H40);
            h.last_occurrences()[0].hash
        };
        let hash_b = {
            h.process_vram(&vram_b, SAT_BASE_H40);
            h.last_occurrences()[0].hash
        };

        let clips = h.animation_clips();
        assert_eq!(clips.len(), 1, "one animated slot → one clip");
        let clip = &clips[0];
        assert!(
            clip.looping,
            "an alternating cycle should be detected as looping"
        );
        assert_ne!(clip.id, 0);
        let poses: std::collections::HashSet<u64> = clip.frames.iter().map(|f| f.pose).collect();
        assert!(
            poses.contains(&hash_a) && poses.contains(&hash_b),
            "the clip should contain both cycling poses"
        );
        assert!(clip.frames.iter().all(|f| f.duration >= 1));
    }

    #[test]
    fn animation_grouper_no_group_for_static_sprite() {
        // Same pattern every frame → only one distinct hash → no group.
        let vram = make_vram(0x100, 80, 80, 1, 1, 0xCC);
        let mut h = SpriteHasher::new();

        for _ in 0..40 {
            h.process_vram(&vram, SAT_BASE_H40);
        }

        let group = h.last_occurrences()[0].anim_group_id;
        assert_eq!(
            group, 0,
            "a static sprite (one distinct hash) must not be grouped"
        );
    }

    // ---- AnimationClip consolidation (C-S1) ----

    fn vd(hashes: &[u64]) -> std::collections::VecDeque<u64> {
        hashes.iter().copied().collect()
    }

    #[test]
    fn clip_consolidates_cycle_with_order_and_timing() {
        // A held 3 frames, B held 2, C held 3 — three full cycles in the window.
        let (a, b, c) = (0x30u64, 0x10u64, 0x20u64); // min hash = b → order starts at b
        let mut hist = Vec::new();
        for _ in 0..3 {
            hist.extend(std::iter::repeat_n(a, 3));
            hist.extend(std::iter::repeat_n(b, 2));
            hist.extend(std::iter::repeat_n(c, 3));
        }
        let clip = consolidate_clip(0xABCD, &vd(&hist)).expect("should detect a clip");
        assert_eq!(clip.id, 0xABCD);
        assert!(clip.looping, "a repeating cycle loops");
        // Rotated to start at the smallest pose hash (b); durations = run lengths.
        assert_eq!(
            clip.frames,
            vec![
                AnimFrame {
                    pose: b,
                    duration: 2
                },
                AnimFrame {
                    pose: c,
                    duration: 3
                },
                AnimFrame {
                    pose: a,
                    duration: 3
                },
            ]
        );
    }

    #[test]
    fn clip_none_for_static_history() {
        assert!(consolidate_clip(1, &vd(&[0xAA, 0xAA, 0xAA, 0xAA])).is_none());
    }

    #[test]
    fn clip_rejects_near_static() {
        // Una pose dominante (50 frames) + poses transitorias (1t) = sprite casi
        // quieto con flicker, no una animación → rechazado (>70% una pose).
        let mut h = vec![0xAAu64; 50];
        h.extend_from_slice(&[0xBB, 0xCC, 0xAA]);
        assert!(consolidate_clip(9, &vd(&h)).is_none());
    }

    #[test]
    fn clip_loops_with_partial_second_cycle() {
        // 1.5 ciclos de A:2,B:2 (período hallado aunque no haya 2 ciclos completos)
        // → debe marcarse looping (antes exigía n>=2*period y daba false).
        let clip = consolidate_clip(3, &vd(&[0xA, 0xA, 0xB, 0xB, 0xA, 0xA, 0xB])).expect("clip");
        assert!(clip.looping);
    }

    #[test]
    fn clip_fallback_for_noisy_history() {
        // No clean period but ≥2 distinct poses → distinct-in-first-seen-order.
        let clip = consolidate_clip(7, &vd(&[0xA, 0xA, 0xB, 0xB, 0xC, 0xA, 0xB]))
            .expect("fallback should still yield a clip");
        assert_eq!(clip.frames.len(), 3);
        assert!(
            !clip.looping,
            "a non-periodic history is not marked looping"
        );
        let poses: std::collections::HashSet<u64> = clip.frames.iter().map(|f| f.pose).collect();
        assert_eq!(poses, [0xA, 0xB, 0xC].into_iter().collect());
    }

    #[test]
    fn sprite_hasher_exposes_clips() {
        // Two patterns alternating at one slot → one clip with both poses.
        let vram_a = make_vram(0x100, 80, 80, 1, 1, 0xAA);
        let vram_b = make_vram(0x100, 80, 80, 1, 1, 0xBB);
        let mut h = SpriteHasher::new();
        for i in 0..48u32 {
            if i % 2 == 0 {
                h.process_vram(&vram_a, SAT_BASE_H40);
            } else {
                h.process_vram(&vram_b, SAT_BASE_H40);
            }
        }
        assert_eq!(
            h.animation_clips().len(),
            1,
            "one animation group → one clip"
        );
        h.process_vram(&vram_a, SAT_BASE_H40);
        let group = h.last_occurrences()[0].anim_group_id;
        assert_ne!(group, 0);
        let clips = h.animation_clips();
        assert_eq!(clips[0].id, group, "clip id == anim_group_id");
        assert_eq!(
            clips[0].frames.len(),
            2,
            "two alternating poses → two frames"
        );
    }

    #[test]
    fn hidden_sprite_skipped() {
        // Sprite with Y = 0 (stored as 128 + (-128) = 0) is off-screen/hidden.
        let vram = make_vram(0x100, 0, -128, 1, 1, 0xFF);
        let mut h = SpriteHasher::new();
        h.process_vram(&vram, SAT_BASE_H40);
        // Y=-128 means top pixel is at -128, below the SPRITE_COORD_OFFSET cutoff.
        // It should be skipped.
        assert_eq!(
            h.last_occurrences().len(),
            0,
            "hidden sprite should be skipped"
        );
    }

    /// Regresión del caso Sonic 2 EHZ: la copia en VRAM de la SAT deja una
    /// cadena de links CÍCLICA (la lista buena vive en el cache interno del
    /// VDP). Un chain-walk queda atrapado en el ciclo (17→68→49→17… en la ROM
    /// real) y nunca llega a los sprites del jugador, que quedan FUERA de la
    /// cadena. El escaneo lineal de los 80 slots debe verlos a todos.
    #[test]
    fn cyclic_link_chain_still_finds_all_sprites() {
        let mut vram = vec![0u8; 65536];
        write_chain(&mut vram, SAT_BASE_H40, 6); // slots 0..5, en pantalla
        // Cerrar el ciclo: slot 3 → 1 (0→1→2→3→1…). Los slots 4 y 5 quedan
        // fuera de la cadena — como el jugador en EHZ.
        wr16(&mut vram, SAT_BASE_H40 + 3 * SAT_ENTRY_SIZE + 2, 1); // word size|link

        let mut h = SpriteHasher::new();
        h.process_vram(&vram, SAT_BASE_H40);
        let occs = h.last_occurrences();
        assert_eq!(occs.len(), 6, "los 6 slots en pantalla, links aparte");
        assert!(
            occs.iter().any(|o| o.slot == 4) && occs.iter().any(|o| o.slot == 5),
            "los sprites fuera de la cadena (el jugador) deben aparecer"
        );
        // Sin duplicados: cada slot en pantalla aparece exactamente una vez.
        let mut slots: Vec<u8> = occs.iter().map(|o| o.slot).collect();
        slots.sort_unstable();
        slots.dedup();
        assert_eq!(
            slots.len(),
            6,
            "un occurrence por slot (sin repetir el ciclo)"
        );
    }

    // ---- SAT auto-detection (SAT_AUTODETECT) ----

    #[test]
    fn autodetect_finds_sat_at_nonstandard_base() {
        // SAT deliberately NOT at SAT_BASE_H40 — a hardcoded 0xD800 would miss it.
        let base = 0xC000;
        let vram = make_vram_chain(base, 6);
        assert_eq!(
            SpriteHasher::detect_sat_base(&vram),
            Some(base),
            "detector must recover the real SAT base from the link chain"
        );

        let mut h = SpriteHasher::new();
        let new = h.process_vram(&vram, SAT_AUTODETECT);
        assert_eq!(new, 6, "autodetect should find all 6 chained sprites");
        assert_eq!(h.last_occurrences().len(), 6);
    }

    #[test]
    fn autodetect_none_on_empty_vram() {
        let vram = vec![0u8; 65536];
        assert_eq!(
            SpriteHasher::detect_sat_base(&vram),
            None,
            "all-zero VRAM has no plausible SAT"
        );
        let mut h = SpriteHasher::new();
        assert_eq!(
            h.process_vram(&vram, SAT_AUTODETECT),
            0,
            "no SAT → no sprites (must not false-positive)"
        );
    }

    #[test]
    fn autodetect_prefers_longer_chain() {
        // A short decoy chain and the real (longer) SAT in the same VRAM:
        // the detector must pick the one with more on-screen sprites.
        let mut vram = vec![0u8; 65536];
        write_chain(&mut vram, 0x2000, 3); // decoy (exactly the minimum)
        write_chain(&mut vram, 0xB800, 12); // real SAT (longer chain)
        assert_eq!(
            SpriteHasher::detect_sat_base(&vram),
            Some(0xB800),
            "detector must prefer the longer, more-populated chain"
        );
    }

    // ---- PoseSetSubstitutor (claim por especificidad) ----

    fn occ_at(hash: u64, x: i16, y: i16) -> SpriteOccurrence {
        occ_sized(hash, x, y, 1, 1)
    }

    fn occ_sized(hash: u64, x: i16, y: i16, w: u8, h: u8) -> SpriteOccurrence {
        SpriteOccurrence {
            hash,
            anim_group_id: 0,
            w_tiles: w,
            h_tiles: h,
            screen_x: x,
            screen_y: y,
            link: 0,
            palette: 0,
            priority: 0,
            slot: 0,
            hflip: 0,
            vflip: 0,
        }
    }

    /// Una pose chica cuyo arreglo es SUBCONJUNTO de una grande (poses vecinas
    /// con distinta cantidad de sprites) NO debe robarle miembros aunque esté
    /// antes en el catálogo: la más específica (más miembros) reclama primero.
    /// Antes (orden de inserción) la chica reclamaba 2 de los 3 occs, la grande
    /// nunca completaba y sus frames mostraban el sub chico + un sprite suelto.
    #[test]
    fn pose_set_larger_pose_claims_before_subset() {
        let mut ps = PoseSetSubstitutor::new();
        // Chica primero (orden de inserción desfavorable a propósito).
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            16,
            8,
            "small.png".into(),
        );
        ps.add_override(
            vec![1, 2, 3],
            Some(vec![(0, 0), (8, 0), (0, 8)]),
            16,
            16,
            "big.png".into(),
        );

        // Frame con la instancia GRANDE completa (la chica coincide como subconjunto).
        let occs = vec![occ_at(1, 100, 50), occ_at(2, 108, 50), occ_at(3, 100, 58)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert_eq!(
            subs.len(),
            1,
            "una sola instancia: la grande; la chica no roba"
        );
        assert_eq!(subs[0].asset_path, "big.png");
        assert!(
            claimed.iter().all(|&c| c),
            "los 3 miembros quedan reclamados"
        );
    }

    /// Robo de ancla en el borde (defecto, Longmoan «Demo Amazona» f443-459):
    /// una pose GRANDE casi toda fuera de pantalla NO debe completar con un
    /// único miembro visible robándole la cabeza compartida a la pose que tiene
    /// MÁS occs reales. Walk 02 (16 miembros) anclaba la cabeza ~23px a la
    /// izquierda del origen real, completaba con 1 hit + 15 tolerados
    /// off-screen y reclamaba antes (más miembros), dejando a Walk back 03
    /// (5-6 occs exactas) sin completar. Gana la EVIDENCIA, no el tamaño.
    #[test]
    fn pose_set_edge_anchor_steal_prefers_real_evidence() {
        let mut ps = PoseSetSubstitutor::new();
        ps.set_screen(320, 224);
        // GRANDE (4 miembros): comparte la "cabeza" (hashes 1 y 2, separados
        // (7,5) igual que en la chica) en rel (27,0)/(34,5); el resto queda a
        // la izquierda → off-screen tolerado al anclar en el borde.
        ps.add_override(
            vec![1, 2, 3, 4],
            Some(vec![(27, 0), (34, 5), (0, 20), (10, 30)]),
            48,
            40,
            "grande.png".into(),
        );
        // CHICA (3 miembros): cabeza en (4,0)/(11,5) + cuerpo visible.
        ps.add_override(
            vec![1, 2, 5],
            Some(vec![(4, 0), (11, 5), (6, 20)]),
            24,
            30,
            "chica.png".into(),
        );

        // Personaje saliendo por la izquierda (origen real de la chica
        // (-10,27)): las dos cabezas y el cuerpo tienen occ. La grande ancla
        // el hash 2 en (1,32) → origen (-33,27): el hash 1 esperado en (-6,27)
        // COINCIDE con la occ real y los miembros 3/4 quedan provablemente
        // invisibles → completa con 2 hits. La chica completa con 3.
        let occs = vec![
            occ_sized(1, -6, 27, 1, 2), // cabeza 8×16
            occ_at(2, 1, 32),           // cabeza 8×8
            occ_sized(5, -4, 47, 2, 1), // cuerpo 16×8
        ];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1, "una sola pose gana los 3 occs");
        assert_eq!(
            subs[0].asset_path, "chica.png",
            "gana la instancia con MÁS occs reales (3 vs 2), no la de más miembros"
        );
        assert!(
            claimed.iter().all(|&c| c),
            "los 3 miembros quedan reclamados"
        );
    }

    /// opción A: pose de paletas MIXTAS (Tyris cuerpo p0 + partes p1) →
    /// un quad POR GRUPO de línea, cada uno con su porción UV proporcional del
    /// MISMO asset, su paleta y la ref E1 de SU línea (el grupo del ancla cae
    /// a la ref clásica).
    #[test]
    fn pose_mixed_palettes_split_into_group_quads() {
        let occp = |hash: u64, x: i16, y: i16, pal: u8| {
            let mut o = occ_sized(hash, x, y, 2, 2); // miembros de 16×16
            o.palette = pal;
            o
        };
        let mut ps = PoseSetSubstitutor::new();
        // 3 miembros: fila superior p0 (cuerpo) + uno debajo p1 (partes).
        ps.add_override_variants(
            vec![1, 2, 3],
            Some(vec![(0, 0), (16, 0), (8, 16)]),
            None,
            None,
            32,
            32,
            0,
            [200, 100, 50],                          // ref clásica (línea del ancla)
            [[0; 3], [40, 80, 120], [0; 3], [0; 3]], // ref por línea: p1 autorada
            "tyris.png".into(),
            String::new(),
            Vec::new(),
        );

        let occs = vec![
            occp(1, 100, 50, 0),
            occp(2, 116, 50, 0),
            occp(3, 108, 66, 1),
        ];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert_eq!(subs.len(), 2, "dos grupos de paleta → dos quads");
        assert!(
            claimed.iter().all(|&c| c),
            "los 3 miembros quedan reclamados"
        );
        let g0 = subs.iter().find(|s| s.palette == 0).expect("grupo p0");
        let g1 = subs.iter().find(|s| s.palette == 1).expect("grupo p1");
        assert_eq!(g0.asset_path, "tyris.png");
        assert_eq!(g1.asset_path, "tyris.png");
        assert_eq!(g0.ref_rgb, [200, 100, 50], "grupo del ancla → ref clásica");
        assert_eq!(g1.ref_rgb, [40, 80, 120], "grupo p1 → ref de SU línea");
        // Bbox pose = (100,50)-(132,82): p0 arriba (32×16), p1 abajo (16×16).
        assert_eq!(
            (g0.screen_x, g0.screen_y, g0.w_px, g0.h_px),
            (100, 50, 32, 16)
        );
        assert_eq!(
            (g1.screen_x, g1.screen_y, g1.w_px, g1.h_px),
            (108, 66, 16, 16)
        );
        let close = |a: f32, b: f32| (a - b).abs() < 1e-6;
        assert!(
            close(g0.u0, 0.0) && close(g0.v0, 0.0) && close(g0.uw, 1.0) && close(g0.vh, 0.5),
            "UV del grupo p0"
        );
        assert!(
            close(g1.u0, 0.25) && close(g1.v0, 0.5) && close(g1.uw, 0.5) && close(g1.vh, 0.5),
            "UV del grupo p1"
        );
    }

    ///  variante por CONTENIDO de paleta — dos candidatos con el MISMO
    /// índice se distinguen por la firma de los slots marcados; la firma se
    /// latchea con la línea ESTABLE (≥30 frames) y sobrevive un fade.
    #[test]
    fn pose_variant_by_palette_content_signature() {
        // CRAM sintética: línea 1 con "ropa roja" en los slots 9-10.
        let mut cram = [0u16; 64];
        cram[16 + 9] = 0x0007; // rojo puro (R=7, empaquetado 3-3-3)
        cram[16 + 10] = 0x0005;
        let slots: u16 = (1 << 9) | (1 << 10);
        let sig_red = palette_signature(&cram, 1, slots);
        let mut cram_blue = cram;
        cram_blue[16 + 9] = 0x01C0; // azul puro (B=7)
        cram_blue[16 + 10] = 0x0140;
        let sig_blue = palette_signature(&cram_blue, 1, slots);
        assert_ne!(sig_red, sig_blue, "contenido distinto → firma distinta");

        // Pose con DOS candidatos del mismo índice de paleta (1), firmas rojo/azul.
        let mk_cand = |sig: u64, asset: &str| {
            (
                VariantKey {
                    palette: 1,
                    hflip: 0,
                    vflip: 0,
                    slots,
                    sig,
                },
                asset.to_string(),
            )
        };
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override_variants(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            None,
            None,
            16,
            8,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            "default.png".into(),
            String::new(),
            vec![
                mk_cand(sig_red, "rojo.png").into(),
                mk_cand(sig_blue, "azul.png").into(),
            ],
        );

        let occp = |hash: u64, x: i16| {
            let mut o = occ_sized(hash, x, 50, 1, 1);
            o.palette = 1;
            o
        };
        let occs = vec![occp(1, 100), occp(2, 108)];

        // Sin CRAM estable todavía → firmas Unknown → empate al menor índice.
        let mut claimed = vec![false; 2];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs[0].asset_path, "rojo.png", "sin latch: menor índice");

        // 30+ frames con la CRAM AZUL estable → el latch identifica "azul".
        for _ in 0..=SIG_STABLE_FRAMES {
            ps.set_cram(&cram_blue);
        }
        let mut claimed = vec![false; 2];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(
            subs[0].asset_path, "azul.png",
            "firma del contenido vivo → gana el candidato azul"
        );

        // Un fade (CRAM cambiando cada frame) NO rompe el latch: la identidad
        // vigente sigue siendo la última estable (azul).
        let mut fade = cram_blue;
        for f in 0..10u16 {
            fade[16 + 9] = f; // línea 1 inestable
            ps.set_cram(&fade);
        }
        let mut claimed = vec![false; 2];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(
            subs[0].asset_path, "azul.png",
            "durante el fade la firma queda LATCHEADA (azul)"
        );

        // La CRAM ROJA estable ≥30 frames → la identidad cambia a "rojo".
        for _ in 0..=SIG_STABLE_FRAMES {
            ps.set_cram(&cram);
        }
        let mut claimed = vec![false; 2];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(
            subs[0].asset_path, "rojo.png",
            "nuevo estado estable → la firma re-identifica (rojo)"
        );
    }

    ///  pose de 1 SPRITE con candidatos — el flip del target sale de
    /// occ.hflip del ANCLA (la geometría de un solo miembro no distingue
    /// caras: los 4 arreglos colapsan) y un candidato con eje de flip COMODÍN
    /// se PRESENTA en la cara observada (espejo sintetizado — paridad con el
    /// auto-espejo por occ del canal per-sprite). El arte propio de una cara
    /// explícita gana exacto, sin síntesis.
    #[test]
    fn single_sprite_flip_candidate_and_wildcard_base_presentation() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override_variants(
            vec![0xAA],
            Some(vec![(0, 0)]),
            None,
            None,
            8,
            8,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            "base.png".into(),
            String::new(),
            vec![
                (
                    VariantKey {
                        palette: -1,
                        hflip: -1,
                        vflip: -1,
                        ..Default::default()
                    },
                    "base.png".to_string(),
                )
                    .into(),
                (
                    VariantKey {
                        palette: 1,
                        hflip: 1,
                        vflip: 0,
                        ..Default::default()
                    },
                    "izq.png".to_string(),
                )
                    .into(),
            ],
        );
        // Cara izquierda con paleta del candidato → arte PROPIO, sin espejo.
        let mut o = occ_sized(0xAA, 60, 60, 1, 1);
        o.palette = 1;
        o.hflip = 1;
        let mut claimed = vec![false; 1];
        let subs = ps.resolve(&[o], &mut claimed);
        assert_eq!(subs[0].asset_path, "izq.png", "arte propio de la cara");
        assert_eq!(subs[0].mirror, 0, "cara explicita exacta -> sin espejo");
        // Paleta SIN candidato + cara izquierda → gana el base comodín y se
        // presenta ESPEJADO a la cara observada.
        let mut o2 = occ_sized(0xAA, 60, 60, 1, 1);
        o2.palette = 2;
        o2.hflip = 1;
        let mut claimed = vec![false; 1];
        let subs = ps.resolve(&[o2], &mut claimed);
        assert_eq!(
            subs[0].asset_path, "base.png",
            "sin candidato de esa paleta"
        );
        assert_eq!(
            subs[0].mirror, 1,
            "base comodin presentado en la cara observada (espejo H)"
        );
    }

    ///  la escalera con firmas — firma > índice de paleta > comodín; una
    /// firma que NO matchea pierde contra el base comodín.
    #[test]
    fn variant_signature_precedence() {
        let t = VariantKey {
            palette: 1,
            hflip: 0,
            vflip: 0,
            ..Default::default()
        };
        let k = |p: i8, slots: u16, sig: u64| VariantKey {
            palette: p,
            hflip: -1,
            vflip: -1,
            slots,
            sig,
        };
        // firma-match con paleta comodín GANA al índice exacto sin firma.
        let cands = [k(1, 0, 0), k(-1, 3, 77)];
        let r = resolve_nearest_variant_sig(t, &cands, &[SigState::None, SigState::Match]);
        assert_eq!(r.index, 1, "firma > índice");
        // firma-mismatch pierde contra el base comodín sin firma.
        let cands = [k(-1, 0, 0), k(1, 3, 77)];
        let r = resolve_nearest_variant_sig(t, &cands, &[SigState::None, SigState::Mismatch]);
        assert_eq!(r.index, 0, "mismatch de firma descalifica");
        // Sin firmas en juego, el +50 uniforme no altera el orden previo.
        let cands = [k(-1, 0, 0), k(1, 0, 0)];
        let r = resolve_nearest_variant_sig(t, &cands, &[SigState::None, SigState::None]);
        assert_eq!(r.index, 1, "sin firmas: índice exacto gana al comodín");
    }

    ///  grupos con solape >15% del área del menor (miembros intercalados)
    /// → quad ÚNICO con el tinte del ancla (comportamiento previo, sin doble
    /// dibujo de la zona compartida).
    #[test]
    fn pose_mixed_palettes_overlapping_groups_fall_back_to_single_quad() {
        let occp = |hash: u64, x: i16, pal: u8| {
            let mut o = occ_sized(hash, x, 50, 2, 2);
            o.palette = pal;
            o
        };
        let mut ps = PoseSetSubstitutor::new();
        // p1 (miembro 3) queda ADENTRO del bbox del grupo p0 (solape total).
        ps.add_override(
            vec![1, 2, 3],
            Some(vec![(0, 0), (16, 0), (8, 0)]),
            32,
            16,
            "mix.png".into(),
        );
        let occs = vec![occp(1, 100, 0), occp(2, 116, 0), occp(3, 108, 1)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1, "solape >15% → quad único");
        assert_eq!(subs[0].palette, 0, "tinte del ancla");
        assert_eq!(
            (subs[0].u0, subs[0].v0, subs[0].uw, subs[0].vh),
            (0.0, 0.0, 1.0, 1.0),
            "quad completo (identidad UV)"
        );
    }

    /// Salida por la DERECHA: un miembro cuyo rect esperado queda totalmente
    /// fuera del área visible (x >= W) se tolera — la pose matchea con los
    /// visibles, el bbox conserva la geometría 1:1 de la captura (incluye el
    /// rect esperado del ausente) y sólo los visibles quedan reclamados.
    #[test]
    fn pose_set_tolerates_member_off_right_edge() {
        let mut ps = PoseSetSubstitutor::new();
        ps.set_screen(320, 224);
        ps.add_override(
            vec![1, 2, 3],
            Some(vec![(0, 0), (8, 0), (16, 0)]),
            24,
            8,
            "pose.png".into(),
        );
        // Origen en x=304 → miembro 3 esperado en x=320 (borde visible: invisible).
        let occs = vec![occ_at(1, 304, 100), occ_at(2, 312, 100)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert_eq!(
            subs.len(),
            1,
            "la pose se detecta con el miembro fuera de pantalla"
        );
        assert_eq!(subs[0].asset_path, "pose.png");
        assert_eq!(subs[0].screen_x, 304);
        assert_eq!(
            subs[0].w_tiles, 3,
            "el bbox incluye el rect esperado del ausente"
        );
        assert!(
            claimed.iter().all(|&c| c),
            "sólo los visibles se reclaman (ambos)"
        );
    }

    /// El límite es el MODO de video vivo: en H32 (256 de ancho, p.ej. Aladdin)
    /// un ausente esperado en x=260 es invisible y se tolera; con el default
    /// H40 (320) esa misma posición está en pantalla y NO se tolera.
    #[test]
    fn pose_set_tolerance_boundary_follows_video_mode() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            16,
            8,
            "pose.png".into(),
        );
        let occs = vec![occ_at(1, 252, 100)]; // miembro 2 esperado en x=260

        // Default 320 de ancho: 260 está en pantalla → ausencia no tolerada.
        let mut claimed = vec![false; occs.len()];
        assert!(ps.resolve(&occs, &mut claimed).is_empty());

        // Modo H32 (256): 260 queda fuera del área visible → tolerada.
        ps.set_screen(256, 224);
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].screen_x, 252);
    }

    /// Salida por ARRIBA (cabeza/torso fuera): el ausente esperado en y <= -(h*8)
    /// se tolera anclando desde el miembro inferior; el bbox arranca en el y
    /// esperado del ausente (negativo).
    #[test]
    fn pose_set_tolerates_member_off_top_edge() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (0, 16)]),
            8,
            24,
            "pose.png".into(),
        );
        // Sólo el miembro de abajo visible en y=0 → el de arriba esperado en
        // y=-16 (1×1 tile → totalmente fuera, tolerado).
        let occs = vec![occ_at(2, 100, 0)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert_eq!(subs.len(), 1);
        assert_eq!(
            subs[0].screen_y, -16,
            "el bbox conserva el origen de captura"
        );
        assert!(claimed[0]);
    }

    /// Anti falso-positivo: un miembro ausente cuya posición esperada cae DENTRO
    /// de pantalla NO se tolera — la pose no matchea.
    #[test]
    fn pose_set_missing_member_on_screen_does_not_match() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            16,
            8,
            "pose.png".into(),
        );
        let occs = vec![occ_at(1, 100, 50)]; // el 2 esperado en (108,50): visible
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert!(
            subs.is_empty(),
            "ausente en posición visible ⇒ no es la pose"
        );
        assert!(!claimed[0]);
    }

    /// Dims AUTORADAS por miembro (fix «Demo Amazona»): una cabeza 8×8 que salió
    /// TOTALMENTE de pantalla se tolera aunque no haya ninguna occ de su hash de
    /// la que copiar dims — sin pose.dims, el fallback (las dims del primer
    /// miembro visible, 32px) la juzgaba "parcialmente visible" y el match caía
    /// en los bordes; además el bbox del sub se engordaba con el rect mal medido.
    #[test]
    fn pose_set_authored_dims_tolerate_offscreen_small_member() {
        let mk = |dims: Option<Vec<(i16, i16)>>| {
            let mut ps = PoseSetSubstitutor::new();
            ps.add_override_variants(
                vec![1, 2],
                Some(vec![(0, 0), (0, 8)]),
                dims,
                None,
                32,
                40,
                0,
                [0, 0, 0],
                [[0; 3]; 4],
                "pose.png".into(),
                String::new(),
                Vec::new(),
            );
            ps
        };
        // Cuerpo (32×32) visible en (10,0); cabeza esperada en (10,-8): con su h
        // REAL (8) queda totalmente fuera (-8+8=0 ≤ 0); con el fallback (32 del
        // cuerpo) "asomaría" y el match se descartaba.
        let occs = vec![occ_sized(2, 10, 0, 4, 4)];
        let mut claimed = vec![false; occs.len()];
        let subs = mk(Some(vec![(8, 8), (32, 32)])).resolve(&occs, &mut claimed);
        assert_eq!(
            subs.len(),
            1,
            "con dims autoradas la cabeza fuera se tolera"
        );
        assert_eq!(subs[0].screen_y, -8, "el bbox conserva la geometría 1:1");
        assert_eq!(subs[0].w_px, 32);
        assert_eq!(subs[0].h_px, 40);
        // Sin dims (pose pre-migración): el fallback la juzga visible → no matchea
        // (comportamiento previo intacto).
        let mut claimed = vec![false; occs.len()];
        assert!(mk(None).resolve(&occs, &mut claimed).is_empty());
    }

    /// base_mirror (flip de presentación de Posar): el asset se autoró sobre el
    /// máster ESPEJADO → al matchear la cara capturada el sub sale con mirror=1
    /// (el render lo voltea a la dirección del juego); en la cara espejada el
    /// doble espejo se anula (mirror=0). Caso real: Run 02 de Tyris (flip="h").
    #[test]
    fn pose_set_base_mirror_xors_into_sub() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override_variants(
            vec![1, 2],
            Some(vec![(0, 0), (12, 16)]),
            None,
            None,
            32,
            24,
            1,
            [0, 0, 0],
            [[0; 3]; 4],
            "pose.png".into(),
            String::new(),
            Vec::new(),
        );
        // Cara CAPTURADA (rel tal cual): cuerpo 4×1 en (100,50), pies 2×1 en (112,66).
        let occs = vec![occ_sized(1, 100, 50, 4, 1), occ_sized(2, 112, 66, 2, 1)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(
            subs[0].mirror, 1,
            "cara capturada + asset espejado → volteo"
        );
        // Cara ESPEJADA (espejo exacto por miembro: cuerpo→0, pies→32−12−16=4).
        let occs = vec![occ_sized(1, 100, 50, 4, 1), occ_sized(2, 104, 66, 2, 1)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(
            subs[0].mirror, 0,
            "cara espejada + asset espejado → tal cual"
        );
    }

    ///  instancia PARCIAL al borde con geometría AMBIGUA (miembros de
    /// hash repetido en fila; solo uno visible, el resto tolerado off-screen):
    /// captura y espejo completan por igual — el AGREEMENT de flips SAT
    /// (occ.flip == member_flip ^ arr_bits) desempata la cara. Sin flips
    /// autorados el orden estable previo se conserva.
    #[test]
    fn pose_set_partial_edge_flip_tiebreak() {
        // Pose: ancla (hash 7) centrada VERTICALMENTE + dos miembros gemelos
        // (hash 0xB) arriba/abajo que INTERCAMBIAN posición bajo el espejo V.
        // Con solo el ancla visible al borde derecho (los gemelos esperados a
        // x>=320 quedan fuera en AMBOS arreglos), captura y espejo V forman
        // candidatas de 1 hit geométricamente equivalentes.
        let mk = |flips: Option<Vec<u8>>| {
            let mut ps = PoseSetSubstitutor::new();
            ps.add_override_variants(
                vec![7, 0xB, 0xB],
                Some(vec![(0, 12), (8, 0), (8, 24)]),
                Some(vec![(8, 8), (8, 8), (8, 8)]),
                flips,
                16,
                32,
                0,
                [0, 0, 0],
                [[0; 3]; 4],
                "pose.png".into(),
                String::new(),
                Vec::new(),
            );
            ps
        };
        let mut occ = occ_sized(7, 312, 100, 1, 1);
        occ.vflip = 1; // el juego dibuja el ancla ESPEJADA en V
        let mut claimed = vec![false; 1];
        let subs = mk(Some(vec![0, 0, 0])).resolve(&[occ], &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(
            subs[0].mirror, 2,
            "flip SAT observado desempata a la cara espejada (V)"
        );
        // occ SIN flip → gana la cara de captura.
        let occ2 = occ_sized(7, 312, 100, 1, 1);
        let mut claimed = vec![false; 1];
        let subs = mk(Some(vec![0, 0, 0])).resolve(&[occ2], &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].mirror, 0, "sin flip observado, cara de captura");
        // Pose LEGACY sin flips → orden estable previo (cara de captura),
        // aunque la occ venga espejada.
        let mut occ3 = occ_sized(7, 312, 100, 1, 1);
        occ3.vflip = 1;
        let mut claimed = vec![false; 1];
        let subs = mk(None).resolve(&[occ3], &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].mirror, 0, "sin flips autorados no hay desempate");
    }

    // ---- Variantes de flip RELATIVO (enano de Golden Axe) ----
    //
    // Geometría real de la Pose 0x10b «Dwarf - Stand 01»: saco, cabeza y
    // cuerpo con rel (0,0)|(14,2)|(7,8) y dims 16×16|24×24|16×24 px (2×2, 3×3
    // y 2×3 tiles). Bbox 38×32 → el espejo H exacto por miembro pone los x en
    // 22|0|15. La variante A tiene el miembro 0 espejado respecto de los otros
    // (flips 1|0|0); la B, todos en la misma cara (0|0|0).

    const DWARF_HASHES: [u64; 3] = [0xD1, 0xD2, 0xD3];
    const DWARF_REL: [(i16, i16); 3] = [(0, 0), (14, 2), (7, 8)];
    const DWARF_DIMS: [(i16, i16); 3] = [(16, 16), (24, 24), (16, 24)];

    fn add_dwarf(ps: &mut PoseSetSubstitutor, flips: Vec<u8>, asset: &str) {
        ps.add_override_variants(
            DWARF_HASHES.to_vec(),
            Some(DWARF_REL.to_vec()),
            Some(DWARF_DIMS.to_vec()),
            Some(flips),
            38,
            32,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            asset.into(),
            String::new(),
            Vec::new(),
        );
    }

    /// Occurrences del enano con origen (ox,oy) y flips H observados por
    /// miembro. `mirrored` = arreglo espejado en H (x relativos 22|0|15).
    fn dwarf_occs(ox: i16, oy: i16, hflips: [u8; 3], mirrored: bool) -> Vec<SpriteOccurrence> {
        let xs: [i16; 3] = if mirrored { [22, 0, 15] } else { [0, 14, 7] };
        (0..3)
            .map(|i| {
                let mut o = occ_sized(
                    DWARF_HASHES[i],
                    ox + xs[i],
                    oy + DWARF_REL[i].1,
                    (DWARF_DIMS[i].0 / 8) as u8,
                    (DWARF_DIMS[i].1 / 8) as u8,
                );
                o.hflip = hflips[i];
                o
            })
            .collect()
    }

    fn resolve_all(ps: &PoseSetSubstitutor, occs: &[SpriteOccurrence]) -> Vec<SpriteSub> {
        let mut claimed = vec![false; occs.len()];
        ps.resolve(occs, &mut claimed)
    }

    /// Dos Poses con los MISMOS sprites y la misma disposición que sólo
    /// difieren en el flip relativo de un miembro: cada frame elige la que
    /// coincide en flips relativos; una Pose sola se sigue reconociendo en la
    /// otra variante (preferencia, no exclusión); y unos flips guardados
    /// corridos por un XOR global (backfill antiguo sobre la cara espejada)
    /// siguen identificando su variante. Antes sólo el acuerdo ABSOLUTO
    /// desempataba y los flips corridos perdían contra la otra variante.
    #[test]
    fn pose_set_flip_variants_prefer_agreeing_pose() {
        let mut ps = PoseSetSubstitutor::new();
        add_dwarf(&mut ps, vec![1, 0, 0], "a.png");
        add_dwarf(&mut ps, vec![0, 0, 0], "b.png");
        // Frame de A (cabeza espejada respecto del cuerpo).
        let subs = resolve_all(&ps, &dwarf_occs(100, 80, [1, 0, 0], false));
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "a.png");
        assert_eq!(subs[0].mirror, 0);
        // Frame de B (todos en la misma cara).
        let subs = resolve_all(&ps, &dwarf_occs(100, 80, [0, 0, 0], false));
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "b.png");
        assert_eq!(subs[0].mirror, 0);
        // A espejada entera: posiciones 22|0|15 y flips 0|1|1 → sigue siendo A,
        // en la cara espejada.
        let subs = resolve_all(&ps, &dwarf_occs(100, 80, [0, 1, 1], true));
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "a.png");
        assert_eq!(subs[0].mirror, 1);
        // Las dos formas a la vez: cada instancia recibe su variante.
        let mut occs = dwarf_occs(40, 80, [1, 0, 0], false);
        occs.extend(dwarf_occs(200, 80, [0, 0, 0], false));
        let mut subs = resolve_all(&ps, &occs);
        subs.sort_by_key(|s| s.screen_x);
        assert_eq!(subs.len(), 2);
        assert_eq!(
            (subs[0].asset_path.as_str(), subs[1].asset_path.as_str()),
            ("a.png", "b.png")
        );
        // Sólo A en el catálogo: un frame de B la sigue reconociendo.
        let mut solo = PoseSetSubstitutor::new();
        add_dwarf(&mut solo, vec![1, 0, 0], "a.png");
        let subs = resolve_all(&solo, &dwarf_occs(100, 80, [0, 0, 0], false));
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "a.png");
        // A guardada con flips CORRIDOS (0|1|1 = 1|0|0 XOR 1): el flip
        // relativo es el mismo → un frame de A sigue eligiendo A.
        let mut shifted = PoseSetSubstitutor::new();
        add_dwarf(&mut shifted, vec![0, 1, 1], "a.png");
        add_dwarf(&mut shifted, vec![0, 0, 0], "b.png");
        let subs = resolve_all(&shifted, &dwarf_occs(100, 80, [1, 0, 0], false));
        assert_eq!(subs.len(), 1);
        assert_eq!(
            subs[0].asset_path, "a.png",
            "los flips relativos identifican la variante aunque estén corridos"
        );
    }

    /// Disposición SIMÉTRICA (pila vertical de 8 px): el espejo H coincide
    /// geométricamente con la captura. Antes se descartaba por posiciones y
    /// una instancia espejada (los dos miembros volteados) elegía la variante
    /// cuyo flip ABSOLUTO coincidía en un miembro (B) sin espejo; ahora
    /// conserva los cuatro arreglos y elige A con mirror 1.
    #[test]
    fn pose_set_symmetric_layout_mirrored_instance() {
        let mut ps = PoseSetSubstitutor::new();
        for (flips, asset) in [(vec![0, 0], "a.png"), (vec![1, 0], "b.png")] {
            ps.add_override_variants(
                vec![0x51, 0x52],
                Some(vec![(0, 0), (0, 8)]),
                Some(vec![(8, 8), (8, 8)]),
                Some(flips),
                8,
                16,
                0,
                [0, 0, 0],
                [[0; 3]; 4],
                asset.into(),
                String::new(),
                Vec::new(),
            );
        }
        let stack = |h0: u8, h1: u8| {
            let mut a = occ_at(0x51, 100, 100);
            let mut b = occ_at(0x52, 100, 108);
            a.hflip = h0;
            b.hflip = h1;
            vec![a, b]
        };
        for ((h0, h1), asset, mirror) in [
            ((0, 0), "a.png", 0),
            ((1, 1), "a.png", 1),
            ((1, 0), "b.png", 0),
            ((0, 1), "b.png", 1),
        ] {
            let subs = resolve_all(&ps, &stack(h0, h1));
            assert_eq!(subs.len(), 1, "observado ({h0},{h1})");
            assert_eq!(subs[0].asset_path, asset, "observado ({h0},{h1})");
            assert_eq!(subs[0].mirror, mirror, "observado ({h0},{h1})");
        }
    }

    /// Una Pose de UN solo sprite conserva el descarte de espejos repetidos:
    /// el render ya aplica el flip de la ocurrencia y el horneado pre-espeja su
    /// HD, así que el sub sale con mirror 0 tenga el flip que tenga.
    #[test]
    fn pose_set_single_member_mirror_unchanged() {
        for (stored, observed) in [(0u8, 1u8), (1, 0), (1, 1)] {
            let mut ps = PoseSetSubstitutor::new();
            ps.add_override_variants(
                vec![0x61],
                Some(vec![(0, 0)]),
                Some(vec![(16, 8)]),
                Some(vec![stored]),
                16,
                8,
                0,
                [0, 0, 0],
                [[0; 3]; 4],
                "one.png".into(),
                String::new(),
                Vec::new(),
            );
            let mut o = occ_sized(0x61, 50, 50, 2, 1);
            o.hflip = observed;
            let subs = resolve_all(&ps, &[o]);
            assert_eq!(subs.len(), 1);
            assert_eq!(subs[0].mirror, 0, "guardado {stored}, observado {observed}");
            assert_eq!(subs[0].pose_key, pose_key_of(&[0x61]));
        }
    }

    /// `pose_key_with_flips`: sólo cuenta el flip RELATIVO al miembro 0. Las
    /// Poses no mixtas (sin flips, uniformes, longitud errónea o un solo
    /// miembro) conservan byte a byte la clave de `pose_key_of`.
    #[test]
    fn pose_key_relative_flips() {
        let h = DWARF_HASHES;
        let base = pose_key_of(&h);
        assert_eq!(pose_key_with_flips(&h, None), base);
        assert_eq!(pose_key_with_flips(&h, Some(&[0, 0, 0])), base);
        assert_eq!(pose_key_with_flips(&h, Some(&[1, 1, 1])), base);
        assert_eq!(pose_key_with_flips(&h, Some(&[3, 3, 3])), base);
        assert_eq!(
            pose_key_with_flips(&h, Some(&[1, 0])),
            base,
            "longitud errónea"
        );
        assert_eq!(
            pose_key_with_flips(&[0x61], Some(&[1])),
            pose_key_of(&[0x61])
        );
        let a = pose_key_with_flips(&h, Some(&[1, 0, 0]));
        assert_ne!(a, base, "una Pose mixta tiene clave propia");
        // Valores fijados: el orden de bytes publicado en
        // IDENTITY_SPECIFICATION (hashes LE y después un byte (f_i ^ f_0) & 3
        // por miembro) no puede cambiar sin romper el contrato.
        assert_eq!(a, 0x11b0_2591_6668_830b);
        assert_eq!(
            pose_key_with_flips(&h, Some(&[0, 1, 0])),
            0x8b77_2d57_5fdb_27ff
        );
        // Espejar o invertir todos los miembros a la vez = la misma Pose.
        assert_eq!(pose_key_with_flips(&h, Some(&[0, 1, 1])), a);
        assert_eq!(pose_key_with_flips(&h, Some(&[2, 3, 3])), a);
        // Otro flip relativo = otra Pose.
        assert_ne!(pose_key_with_flips(&h, Some(&[0, 1, 0])), a);
        assert_ne!(pose_key_with_flips(&h, Some(&[2, 0, 0])), a);
    }

    /// La transición entre las dos variantes de flip de la misma Pose se
    /// dispara: cada variante emite su propio `pose_key`. Antes las dos
    /// compartían clave y el TweenPlayer cortaba sin intermedio.
    #[test]
    fn tween_fires_between_flip_variants() {
        let mut ps = PoseSetSubstitutor::new();
        add_dwarf(&mut ps, vec![1, 0, 0], "a.png");
        add_dwarf(&mut ps, vec![0, 0, 0], "b.png");
        let mut p = TweenPlayer::new();
        p.parse_toml("[[tween]]\ntarget = \"b.png\"\nfrom = \"a.png\"\nframes = [\"ab.png\"]\n");
        let mut step = |hflips: [u8; 3]| {
            let subs = resolve_all(&ps, &dwarf_occs(100, 80, hflips, false));
            assert_eq!(subs.len(), 1);
            let s = &subs[0];
            let cx = s.screen_x as i64 + s.w_px as i64 / 2;
            let cy = s.screen_y as i64 + s.h_px as i64 / 2;
            p.begin_frame();
            p.resolve(&s.asset_path, s.pose_key, cx, cy)
        };
        assert_eq!(step([1, 0, 0]), "a.png");
        assert_eq!(step([0, 0, 0]), "ab.png", "el intermedio se dispara");
    }

    /// Las dos variantes horneadas como `[[pose]]` con `flips` distintos se
    /// cargan del pack, cada frame elige la suya y sus `pose_key` difieren
    /// (la no mixta conserva la clave de siempre).
    #[test]
    fn pose_set_pack_flip_variants_parse() {
        let mut ps = PoseSetSubstitutor::new();
        ps.parse_toml(concat!(
            "[[pose]]\nhashes = [\"0xd1\", \"0xd2\", \"0xd3\"]\nasset = \"a.png\"\n",
            "rel = \"0,0|14,2|7,8\"\ndims = \"16,16|24,24|16,24\"\nflips = \"1|0|0\"\n",
            "[[pose]]\nhashes = [\"0xd1\", \"0xd2\", \"0xd3\"]\nasset = \"b.png\"\n",
            "rel = \"0,0|14,2|7,8\"\ndims = \"16,16|24,24|16,24\"\nflips = \"0|0|0\"\n",
        ));
        assert_eq!(ps.catalog_len(), 2);
        let a = resolve_all(&ps, &dwarf_occs(100, 80, [1, 0, 0], false));
        let b = resolve_all(&ps, &dwarf_occs(100, 80, [0, 0, 0], false));
        assert_eq!((a.len(), b.len()), (1, 1));
        assert_eq!(a[0].asset_path, "a.png");
        assert_eq!(b[0].asset_path, "b.png");
        assert_ne!(a[0].pose_key, b[0].pose_key);
        assert_eq!(
            a[0].pose_key,
            pose_key_with_flips(&DWARF_HASHES, Some(&[1, 0, 0]))
        );
        assert_eq!(b[0].pose_key, pose_key_of(&DWARF_HASHES));
    }

    /// Una pose SIN flips frente a otra CON flips sobre las mismas
    /// ocurrencias: el acuerdo relativo es neutro para la primera (unos flips
    /// desconocidos nunca separan) y un solo acierto no trae evidencia
    /// relativa, así que sólo el acuerdo ABSOLUTO desempata, como antes, y si
    /// no hay acuerdo queda el orden estable de la fase 1.
    #[test]
    fn pose_set_flips_vs_no_flips_keep_stable_order() {
        let add = |ps: &mut PoseSetSubstitutor,
                   hashes: Vec<u64>,
                   rel: Vec<(i16, i16)>,
                   flips: Option<Vec<u8>>,
                   w: u16,
                   asset: &str| {
            let dims = vec![(8, 8); hashes.len()];
            ps.add_override_variants(
                hashes,
                Some(rel),
                Some(dims),
                flips,
                w,
                8,
                0,
                [0, 0, 0],
                [[0; 3]; 4],
                asset.into(),
                String::new(),
                Vec::new(),
            );
        };
        // Compuesta de 3 miembros sin flips y una parte de 1 miembro con
        // flips [0]; sólo el ancla visible al borde derecho, volteada en H.
        let mut ps = PoseSetSubstitutor::new();
        add(
            &mut ps,
            vec![0xA1, 0xA2, 0xA3],
            vec![(0, 0), (8, 0), (16, 0)],
            None,
            24,
            "big.png",
        );
        add(
            &mut ps,
            vec![0xA1],
            vec![(0, 0)],
            Some(vec![0]),
            8,
            "small.png",
        );
        let mut o = occ_at(0xA1, 312, 100);
        o.hflip = 1;
        let subs = resolve_all(&ps, &[o]);
        assert_eq!(subs.len(), 1);
        assert_eq!(
            subs[0].asset_path, "big.png",
            "un acierto no decide por flips"
        );
        // Mismos dos sprites, una pose sin flips (antes en el orden) y otra
        // con flips 0|0 en una disposición NO simétrica en H.
        let mut ps = PoseSetSubstitutor::new();
        let pair = || (vec![0x71, 0x72], vec![(0, 0), (8, 0)]);
        let (h, r) = pair();
        add(&mut ps, h, r, None, 16, "plain.png");
        let (h, r) = pair();
        add(&mut ps, h, r, Some(vec![0, 0]), 16, "flips.png");
        let occs = |hf: u8| {
            let mut a = occ_at(0x71, 100, 100);
            let mut b = occ_at(0x72, 108, 100);
            a.hflip = hf;
            b.hflip = hf;
            vec![a, b]
        };
        // Observado 1|1: ningún arreglo coincide en flip absoluto → orden
        // estable, gana la pose sin flips.
        let subs = resolve_all(&ps, &occs(1));
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "plain.png");
        // Observado 0|0: el acuerdo absoluto prefiere la pose con flips.
        let subs = resolve_all(&ps, &occs(0));
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "flips.png");
    }

    /// Los flips de un override vivo se enmascaran con `& 3` como al parsear
    /// el pack: un bit fuera de rango no cambia la resolución.
    #[test]
    fn pose_set_override_flips_masked() {
        let mut ps = PoseSetSubstitutor::new();
        add_dwarf(&mut ps, vec![5, 4, 4], "a.png");
        add_dwarf(&mut ps, vec![0, 0, 0], "b.png");
        let subs = resolve_all(&ps, &dwarf_occs(100, 80, [1, 0, 0], false));
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "a.png");
        assert_eq!(subs[0].mirror, 0);
        assert_eq!(
            subs[0].pose_key,
            pose_key_with_flips(&DWARF_HASHES, Some(&[1, 0, 0]))
        );
    }

    /// Las poses LEGACY (sin rel) no ganan tolerancia: sin offsets no hay
    /// posición esperada computable → siguen exigiendo el set completo.
    #[test]
    fn pose_set_legacy_still_requires_full_set() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(vec![1, 2], None, 0, 0, "pose.png".into());
        let occs = vec![occ_at(1, 330, 100)]; // cerca del borde, hash 2 ausente
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert!(subs.is_empty());
    }

    /// Espejo con miembros de TAMAÑOS MIXTOS (el caso Tyris): el espejo exacto
    /// por miembro es x' = Wpx − x − w_i. Un cuerpo de 32px centrado no se mueve
    /// al espejar, pero los pies de 16px descentrados (rel 12) pasan a rel 4 —
    /// la aproximación uniforme (max_rel − x) los corría mal y la cara espejada
    /// nunca matcheaba completa.
    #[test]
    fn pose_set_mirrored_match_with_mixed_member_sizes() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (12, 16)]),
            32,
            24,
            "pose.png".into(),
        );
        // Cara espejada: cuerpo (4×1, 32px) queda en 0; pies (2×1) en 32−12−16=4.
        let occs = vec![occ_sized(1, 100, 50, 4, 1), occ_sized(2, 104, 66, 2, 1)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert_eq!(subs.len(), 1, "la cara espejada matchea con dims reales");
        assert_eq!(subs[0].screen_x, 100);
        assert!(claimed.iter().all(|&c| c));
    }

    /// Regresión con los DATOS REALES de «Tyris Flare - Walk 02» (Golden Axe,
    /// Demo Amazona): capturada en el frame 204 (cara hflip, rel de abajo) y
    /// vista espejada en el frame 551 en esas posiciones absolutas. El espejo
    /// exacto por miembro debe matchear los 5 — incluidos los pies (2×1 en
    /// rel 12,56 → espejados a 4,56).
    #[test]
    fn pose_set_tyris_walk02_matches_frame_551() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2, 3, 4, 5],
            Some(vec![(8, 0), (4, 8), (0, 24), (8, 40), (12, 56)]),
            32,
            64,
            "tyris.png".into(),
        );
        let occs = vec![
            occ_sized(1, 190, 66, 2, 1),
            occ_sized(2, 186, 74, 3, 2),
            occ_sized(3, 182, 90, 4, 2),
            occ_sized(4, 190, 106, 2, 2),
            occ_sized(5, 186, 122, 2, 1), // los pies, espejados en su lugar
        ];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert_eq!(
            subs.len(),
            1,
            "la cara espejada del frame 551 matchea completa"
        );
        assert!(
            claimed.iter().all(|&c| c),
            "los 5 miembros reclamados (pies incluidos)"
        );
        assert_eq!(subs[0].screen_x, 182);
        assert_eq!(subs[0].screen_y, 66);
        assert_eq!(subs[0].w_px, 32);
        assert_eq!(subs[0].h_px, 64);
        assert_eq!(
            subs[0].mirror, 1,
            "arreglo espejo-H → el render voltea el asset canónico a SU dirección"
        );
    }

    /// El sub de pose lleva el bbox EXACTO en píxeles (p.ej. 29×8): truncarlo a
    /// tiles (24 px) achataba el HD/snapshot al dibujarlo (deformación visible
    /// al armar poses cuyo bbox no es múltiplo de 8).
    #[test]
    fn pose_set_sub_carries_exact_pixel_bbox() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (21, 0)]),
            29,
            8,
            "pose.png".into(),
        );
        let occs = vec![occ_at(1, 100, 50), occ_at(2, 121, 50)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].w_px, 29, "bbox exacto, no tile-múltiplo");
        assert_eq!(subs[0].h_px, 8);
        assert_eq!(
            subs[0].w_tiles, 3,
            "los tiles truncados se conservan (compat)"
        );
    }

    /// La chica sigue matcheando sola cuando la grande NO está completa en el
    /// frame (su propio frame de la animación).
    #[test]
    fn pose_set_subset_still_matches_alone() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            16,
            8,
            "small.png".into(),
        );
        ps.add_override(
            vec![1, 2, 3],
            Some(vec![(0, 0), (8, 0), (0, 8)]),
            16,
            16,
            "big.png".into(),
        );

        let occs = vec![occ_at(1, 100, 50), occ_at(2, 108, 50)]; // sin el hash 3
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);

        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "small.png");
    }

    /// Vestuario: la máscara acompaña SOLO al asset BASE (decisión de producto
    /// 2026-08-18) — un candidato de variante es recolor autorado a mano y su
    /// quad sale sin máscara; el base compitiendo de comodín (mismo asset id)
    /// sí la lleva.
    #[test]
    fn pose_set_mask_only_on_base_asset() {
        // Sin candidatos: el sub del base lleva la máscara.
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override_variants(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            None,
            None,
            16,
            8,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            "base.png".into(),
            "vestuario.png".into(),
            Vec::new(),
        );
        let occs = vec![occ_at(1, 100, 50), occ_at(2, 108, 50)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].mask_path, "vestuario.png");

        // Candidato EXACTO para la paleta observada (0) → gana el recolor
        // autorado y la máscara NO viaja.
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override_variants(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            None,
            None,
            16,
            8,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            "base.png".into(),
            "vestuario.png".into(),
            vec![
                (
                    VariantKey {
                        palette: 0,
                        hflip: 0,
                        vflip: 0,
                        ..Default::default()
                    },
                    "variante_p0.png".into(),
                )
                    .into(),
            ],
        );
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "variante_p0.png");
        assert_eq!(subs[0].mask_path, "", "recolor autorado: sin Vestuario");

        // El base compitiendo de COMODÍN -1/-1/-1 (forma real del pack) más
        // una variante de OTRA paleta: gana el comodín → mask presente.
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override_variants(
            vec![1, 2],
            Some(vec![(0, 0), (8, 0)]),
            None,
            None,
            16,
            8,
            0,
            [0, 0, 0],
            [[0; 3]; 4],
            "base.png".into(),
            "vestuario.png".into(),
            vec![
                (
                    VariantKey {
                        palette: -1,
                        hflip: -1,
                        vflip: -1,
                        ..Default::default()
                    },
                    "base.png".into(),
                )
                    .into(),
                (
                    VariantKey {
                        palette: 2,
                        hflip: 0,
                        vflip: 0,
                        ..Default::default()
                    },
                    "variante_p2.png".into(),
                )
                    .into(),
            ],
        );
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "base.png");
        assert_eq!(
            subs[0].mask_path, "vestuario.png",
            "el comodín ES el base (mismo id) → la máscara viaja"
        );
    }

    /// Vestuario en el pack: `mask` se parsea de `[[pose]]` y llega al sub; un
    /// pack viejo (sin el campo) emite mask_path vacío — retrocompatible.
    #[test]
    fn pose_set_parses_mask_from_pack_toml() {
        let mut ps = PoseSetSubstitutor::new();
        ps.parse_toml(concat!(
            "[[pose]]\n",
            "hashes = [\"0x1\", \"0x2\"]\n",
            "rel = \"0,0|8,0\"\n",
            "max_w = 16\n",
            "max_h = 8\n",
            "asset = \"aaaa1111\"\n",
            "mask = \"mmmm2222\"\n",
            "\n",
            "[[pose]]\n",
            "hashes = [\"0x7\"]\n",
            "rel = \"0,0\"\n",
            "max_w = 8\n",
            "max_h = 8\n",
            "asset = \"bbbb3333\"\n"
        ));
        let occs = vec![occ_at(1, 100, 50), occ_at(2, 108, 50), occ_at(7, 200, 80)];
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 2);
        let with = subs.iter().find(|s| s.asset_path == "aaaa1111").unwrap();
        let without = subs.iter().find(|s| s.asset_path == "bbbb3333").unwrap();
        assert_eq!(with.mask_path, "mmmm2222");
        assert_eq!(without.mask_path, "", "pack sin `mask` → sin máscara");
    }

    // ---- Spec 018, PT-4: resolver único, zonas y técnica desconocida ----

    fn state(palette: u8, hflip: u8) -> PoseState {
        PoseState {
            palette,
            hflip,
            vflip: 0,
            face: hflip,
        }
    }

    /// Un pack con una pose en (1); `body` son sus claves y variantes. Están
    /// en el pack todos los archivos menos los que empiezan con "no_".
    fn pack_pose(body: &str) -> PoseSetSubstitutor {
        let mut ps = PoseSetSubstitutor::new();
        ps.parse_toml_in(
            &format!(
                "[[pose]]\nhashes = [\"0x1\"]\nrel = \"0,0\"\nflips = \"0\"\n\
                 ref = \"10,20,30\"\n{body}"
            ),
            |a| !a.starts_with("no_"),
        );
        ps
    }

    /// Paleta con firma en los slots 1-2, y la CRAM que la muestra en la
    /// línea 0 (estable).
    fn signed(ps: &mut PoseSetSubstitutor, word: u16) -> u64 {
        let mut cram = [0u16; 64];
        cram[1] = word;
        cram[2] = word >> 1;
        for _ in 0..=SIG_STABLE_FRAMES + 1 {
            ps.set_cram(&cram);
        }
        palette_signature(&cram, 0, 0b110)
    }

    /// RF-12: paleta y orientación; después sólo paleta; después sólo
    /// orientación; al final, la base. Sacando la ganadora gana la siguiente.
    #[test]
    fn variant_order_of_rf12() {
        let sig = signed(&mut PoseSetSubstitutor::new(), 0x155);
        let variant = |name: &str, palette: bool, hflip: i8| {
            let key = if palette {
                format!("slots = \"1|2\"\nsig = \"{sig:#x}\"\n")
            } else {
                String::new()
            };
            format!("[[pose.variant]]\nhflip = {hflip}\nasset = \"{name}\"\n{key}")
        };
        let all = [
            ("base", variant("base", false, -1)),
            ("orientation", variant("orientation", false, 1)),
            ("palette", variant("palette", true, -1)),
            ("both", variant("both", true, 1)),
        ];
        for n in (1..=all.len()).rev() {
            for reversed in [false, true] {
                let mut list: Vec<&str> = all[..n].iter().map(|(_, t)| t.as_str()).collect();
                if reversed {
                    list.reverse(); // el orden en el archivo no decide
                }
                let mut ps = pack_pose(&format!("asset = \"base\"\n{}", list.concat()));
                signed(&mut ps, 0x155);
                let look = ps.pack_look(1, state(0, 1)).unwrap();
                assert_eq!(look.asset, all[n - 1].0, "{n} variantes");
            }
        }
        // Con otra paleta, las que piden ésta no se usan.
        let list: String = all.iter().map(|(_, t)| t.as_str()).collect();
        let mut ps = pack_pose(&format!("asset = \"base\"\n{list}"));
        signed(&mut ps, 0x02A);
        assert_eq!(ps.pack_look(1, state(0, 1)).unwrap().asset, "orientation");
        assert_eq!(ps.pack_look(1, state(0, 0)).unwrap().asset, "base");
    }

    /// RF-13: sin variante para una orientación se usa el espejo de la que hay.
    #[test]
    fn variant_of_the_other_orientation_is_mirrored() {
        let ps = pack_pose(
            "asset = \"base\"\n[[pose.variant]]\npalette = 2\nhflip = 0\nvflip = 0\nasset = \"v\"\n",
        );
        let same = ps.pack_look(1, state(2, 0)).unwrap();
        let other = ps.pack_look(1, state(2, 1)).unwrap();
        assert_eq!((same.asset.as_str(), same.synth_mirror), ("v", 0));
        assert_eq!((other.asset.as_str(), other.synth_mirror), ("v", 1));
    }

    /// RF-10: la variante dice sólo lo que cambia. Tres colores, una imagen y
    /// un archivo de zonas (criterio 2).
    #[test]
    fn three_colours_share_the_image_and_the_zones() {
        let ps = pack_pose(
            "asset = \"enemy\"\nmask = \"skin\"\nzones = \"parts\"\n\
             [[pose.variant]]\nasset = \"enemy\"\n\
             [[pose.variant]]\npalette = 1\nref = \"1,2,3\"\nzone0 = \"120,0,0\"\n\
             [[pose.variant]]\npalette = 2\nzone0 = \"-90,20,-10\"\nzone3 = \"999,-999,5\"\n",
        );
        let base = ps.pack_look(1, state(0, 0)).unwrap();
        let one = ps.pack_look(1, state(1, 0)).unwrap();
        let two = ps.pack_look(1, state(2, 0)).unwrap();
        for l in [&base, &one, &two] {
            assert_eq!((l.asset.as_str(), l.mask.as_str()), ("enemy", "skin"));
        }
        // Sin ajustes no hacen falta las zonas: el camino de siempre.
        assert_eq!(
            (base.zones.as_str(), base.zone),
            ("", ZoneAdjust::default())
        );
        assert_eq!(base.ref_rgb, [10, 20, 30]);
        assert_eq!((one.zones.as_str(), one.zone[0].hue), ("parts", 120));
        assert_eq!(one.ref_rgb, [1, 2, 3]);
        assert_eq!(two.zone[0], ColorAdjust::clamped(-90, 20, -10));
        assert_eq!(
            two.zone[3],
            ColorAdjust {
                hue: 180,
                sat: -100,
                val: 5
            }
        );
        assert_eq!(ps.catalog_assets(), ["enemy", "parts"]);

        // Las dos entradas dan lo mismo: el matcher por hash y pack_look.
        let occs = vec![occ_pal(1, 50, 50, 1)];
        let subs = ps.resolve(&occs, &mut [false]);
        assert_eq!(subs[0].asset_path, one.asset);
        assert_eq!(subs[0].mask_path, one.mask);
        assert_eq!(subs[0].zones_path, one.zones);
        assert_eq!(subs[0].zone, one.zone);
        assert_eq!(subs[0].ref_rgb, one.ref_rgb);
        assert_eq!(subs[0].mirror, one.synth_mirror);
    }

    /// Una máscara y unas zonas describen UNA imagen: con otra imagen, la
    /// variante usa las suyas o ninguna.
    #[test]
    fn another_image_does_not_inherit_mask_or_zones() {
        let ps = pack_pose(
            "asset = \"enemy\"\nmask = \"skin\"\nzones = \"parts\"\n\
             [[pose.variant]]\npalette = 1\nasset = \"other\"\nzone3 = \"10,0,0\"\n\
             [[pose.variant]]\npalette = 2\nasset = \"other\"\nmask = \"m2\"\nzones = \"z2\"\nzone0 = \"10,0,0\"\n",
        );
        let one = ps.pack_look(1, state(1, 0)).unwrap();
        assert_eq!((one.mask.as_str(), one.zones.as_str()), ("", ""));
        assert_eq!(one.zone[3].hue, 10);
        let two = ps.pack_look(1, state(2, 0)).unwrap();
        assert_eq!((two.mask.as_str(), two.zones.as_str()), ("m2", "z2"));
    }

    /// RF-4: si a una variante le falta un archivo, ese estado usa la base y
    /// se avisa. Si falta la imagen base, queda el original.
    #[test]
    fn missing_files_fall_back_one_level() {
        let ps = pack_pose(
            "asset = \"enemy\"\nzones = \"no_parts\"\n\
             [[pose.variant]]\npalette = 1\nzone0 = \"120,0,0\"\n\
             [[pose.variant]]\npalette = 2\nasset = \"no_image\"\n",
        );
        for palette in [1, 2] {
            let l = ps.pack_look(1, state(palette, 0)).unwrap();
            assert_eq!((l.asset.as_str(), l.zone), ("enemy", ZoneAdjust::default()));
            assert_eq!(l.ref_rgb, [10, 20, 30], "el tinte de la base");
        }
        assert_eq!(ps.notes().len(), 2, "{:?}", ps.notes());
        assert!(
            pack_pose("asset = \"no_image\"\n")
                .pack_look(1, state(0, 0))
                .is_none()
        );
    }

    /// RF-24: una técnica desconocida avisa, usa lo que traiga del nivel
    /// anterior y no arrastra al resto del archivo, tampoco con tipos nuevos.
    #[test]
    fn unknown_technique_warns_and_falls_back() {
        let mut ps = PoseSetSubstitutor::new();
        ps.parse_toml_in(
            "[[pose]]\nhashes = [\"0x1\"]\ntechnique = \"pbr\"\nasset = \"a\"\nnormal = \"n\"\n\
             [[pose]]\nhashes = [\"0x2\"]\ntechnique = { name = \"3d\" }\n\
             [[pose]]\nhashes = [\"0x3\"]\nasset = \"c\"\nzones = [\"x\"]\n\
             [[pose.variant]]\nasset = \"c\"\n\
             [[pose.variant]]\npalette = 1\ntechnique = \"pbr\"\n\
             [[pose.variant]]\npalette = 2\ntechnique = \"pbr\"\nasset = \"c2\"\n\
             [[pose.variant]]\npalette = 3\ntechnique = \"image\"\nasset = \"c3\"\nzone0 = 7\n",
            |_| true,
        );
        let asset = |pos, pal| ps.pack_look(pos, state(pal, 0)).map(|l| l.asset);
        assert_eq!(asset(1, 0).as_deref(), Some("a"), "la imagen base");
        assert_eq!(asset(2, 0), None, "el original");
        assert_eq!(asset(3, 1).as_deref(), Some("c"));
        assert_eq!(asset(3, 2).as_deref(), Some("c2"));
        assert_eq!(asset(3, 3).as_deref(), Some("c3"));
        assert_eq!(ps.notes().len(), 4, "{:?}", ps.notes());
    }

    /// Una pose capturada ya espejada por el VDP: la base como comodín se
    /// dibuja como se autoró, igual que sin variantes.
    #[test]
    fn base_of_a_pose_captured_flipped_is_not_mirrored() {
        let pose = |variants: &str| {
            let mut ps = PoseSetSubstitutor::new();
            ps.parse_toml(&format!(
                "[[pose]]\nhashes = [\"0x1\", \"0x2\"]\nrel = \"0,0|8,0\"\n\
                 flips = \"1|1\"\nasset = \"a\"\n{variants}"
            ));
            ps
        };
        let base = "[[pose.variant]]\npalette = -1\nasset = \"a\"\n";
        let seen = |h: u8, x1: i16, x2: i16| {
            [occ_at(1, x1, 50), occ_at(2, x2, 50)].map(|o| SpriteOccurrence { hflip: h, ..o })
        };
        for (h, x1, x2, mirror) in [(1, 100, 108, 0), (0, 108, 100, 1)] {
            for body in ["", base] {
                let subs = pose(body).resolve(&seen(h, x1, x2), &mut [false; 2]);
                assert_eq!(subs[0].mirror, mirror, "hflip {h}, variantes {body:?}");
            }
        }
    }

    /// Una variante por orientación que sólo cambia el color dibuja la imagen
    /// de la pose, con la misma cara que la base.
    #[test]
    fn colour_by_orientation_keeps_the_facing_of_the_base() {
        for flip in ["", "flip = \"h\"\n"] {
            let ps = pack_pose(&format!(
                "asset = \"base\"\n{flip}[[pose.variant]]\nasset = \"base\"\n\
                 [[pose.variant]]\nhflip = 1\nzone3 = \"40,0,0\"\n"
            ));
            let base = ps.pack_look(1, state(0, 0)).unwrap();
            let back = ps.pack_look(1, state(0, 1)).unwrap();
            assert_eq!((base.zone[3].hue, back.zone[3].hue), (0, 40));
            assert_eq!(back.synth_mirror, base.synth_mirror ^ 1, "{flip}");
        }
    }

    /// Un override que reconoce otro matcher no compite acá, pero dice con qué
    /// se dibuja.
    #[test]
    fn an_override_recognized_apart_only_gives_its_look() {
        let mut ps = PoseSetSubstitutor::new();
        let occs = [occ_pal(0xA1, 10, 10, 0)];
        ps.add_override(vec![0xA1], Some(vec![(0, 0)]), 8, 8, "hd".into());
        assert_eq!(ps.resolve(&occs, &mut [false]).len(), 1);
        ps.set_last_override_recognized_apart();
        let mut claimed = [false];
        assert!(ps.resolve(&occs, &mut claimed).is_empty() && !claimed[0]);
        assert_eq!(ps.override_look(0, state(0, 0)).unwrap().asset, "hd");
        assert!(ps.override_look(1, state(0, 0)).is_none());
    }

    // ---- Spec 002, BR-019: miembros de cada reemplazo (RF-7.3) ----

    fn occ_pal(hash: u64, x: i16, y: i16, palette: u8) -> SpriteOccurrence {
        SpriteOccurrence {
            palette,
            ..occ_at(hash, x, y)
        }
    }

    fn members_of(owners: &[u32], sub: usize) -> Vec<usize> {
        owners
            .iter()
            .enumerate()
            .filter(|(_, o)| **o == sub as u32)
            .map(|(i, _)| i)
            .collect()
    }

    /// RF-7.3: a three-sprite pose reports exactly its three members; an
    /// unrelated sprite in the frame keeps no owner.
    #[test]
    fn pose_members_rf_7_3_three_sprite_pose_reports_its_members() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2, 3],
            Some(vec![(0, 0), (8, 0), (16, 0)]),
            24,
            8,
            "pose.png".into(),
        );
        let occs = vec![
            occ_at(9, 40, 40), // ajeno
            occ_at(1, 100, 50),
            occ_at(2, 108, 50),
            occ_at(3, 116, 50),
        ];
        let mut claimed = vec![false; occs.len()];
        let (subs, owners) = ps.resolve_with_owners(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(members_of(&owners, 0), vec![1, 2, 3]);
        assert_eq!(owners[0], NO_OWNER, "el sprite ajeno no tiene dueño");
        assert_eq!(claimed, vec![false, true, true, true]);
    }

    /// RF-7.3: with a member tolerated off-screen, only the visible members are
    /// reported, the same ones that are claimed.
    #[test]
    fn pose_members_rf_7_3_offscreen_member_reports_only_visible() {
        let mut ps = PoseSetSubstitutor::new();
        ps.set_screen(320, 224);
        ps.add_override(
            vec![1, 2, 3],
            Some(vec![(0, 0), (8, 0), (16, 0)]),
            24,
            8,
            "pose.png".into(),
        );
        let occs = vec![occ_at(1, 304, 100), occ_at(2, 312, 100)];
        let mut claimed = vec![false; occs.len()];
        let (subs, owners) = ps.resolve_with_owners(&occs, &mut claimed);
        assert_eq!(subs.len(), 1);
        assert_eq!(members_of(&owners, 0), vec![0, 1]);
        assert!(claimed.iter().all(|&c| c));
    }

    /// RF-7.3: two instances of the same pose report their own members, never
    /// the other instance's.
    #[test]
    fn pose_members_rf_7_3_two_instances_keep_their_own_members() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![0xaa, 0xbb],
            Some(vec![(0, 0), (16, 0)]),
            0,
            0,
            "pose.png".into(),
        );
        let occs = vec![
            occ_at(0xaa, 10, 10),
            occ_at(0xbb, 26, 10),
            occ_at(0xaa, 200, 90),
            occ_at(0xbb, 216, 90),
        ];
        let mut claimed = vec![false; occs.len()];
        let (subs, owners) = ps.resolve_with_owners(&occs, &mut claimed);
        assert_eq!(subs.len(), 2);
        for (s, sub) in subs.iter().enumerate() {
            let members = members_of(&owners, s);
            assert_eq!(members.len(), 2, "cada instancia tiene sus dos miembros");
            for i in members {
                assert!(
                    (occs[i].screen_y - sub.screen_y).abs() < 8,
                    "el miembro {i} pertenece al reemplazo {s}"
                );
            }
        }
        assert_ne!(owners[0], owners[2]);
    }

    /// RF-7.3: a pose split into palette groups maps each member to the quad of
    /// its own group.
    #[test]
    fn pose_members_rf_7_3_palette_groups_map_to_group_quad() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2],
            Some(vec![(0, 0), (32, 0)]),
            40,
            8,
            "pose.png".into(),
        );
        let occs = vec![occ_pal(1, 100, 50, 0), occ_pal(2, 132, 50, 1)];
        let mut claimed = vec![false; occs.len()];
        let (subs, owners) = ps.resolve_with_owners(&occs, &mut claimed);
        assert_eq!(subs.len(), 2, "un quad por grupo de paleta disjunto");
        for (i, o) in occs.iter().enumerate() {
            assert_eq!(subs[owners[i] as usize].palette, o.palette);
        }
    }

    /// RF-7.3: reporting owners never changes what is claimed or emitted,
    /// including legacy set-only poses.
    #[test]
    fn pose_members_rf_7_3_claims_identical_to_resolve() {
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![1, 2, 3],
            Some(vec![(0, 0), (8, 0), (16, 0)]),
            24,
            8,
            "inst.png".into(),
        );
        ps.add_override(vec![7, 8], None, 0, 0, "legacy.png".into());
        let occs = vec![
            occ_at(1, 100, 50),
            occ_at(2, 108, 50),
            occ_at(3, 116, 50),
            occ_at(7, 10, 10),
            occ_at(8, 18, 10),
            occ_at(5, 60, 60),
        ];
        let mut a = vec![false; occs.len()];
        let mut b = vec![false; occs.len()];
        let subs_a = ps.resolve(&occs, &mut a);
        let (subs_b, owners) = ps.resolve_with_owners(&occs, &mut b);
        assert_eq!(a, b);
        assert_eq!(subs_a.len(), subs_b.len());
        for (x, y) in subs_a.iter().zip(&subs_b) {
            assert_eq!(x.asset_path, y.asset_path);
            assert_eq!((x.screen_x, x.screen_y), (y.screen_x, y.screen_y));
        }
        for (i, &c) in b.iter().enumerate() {
            assert_eq!(c, owners[i] != NO_OWNER, "dueño ⇔ reclamado ({i})");
        }
        let legacy = subs_b
            .iter()
            .position(|s| s.asset_path == "legacy.png")
            .unwrap();
        assert_eq!(members_of(&owners, legacy), vec![3, 4]);
    }

    // -- Spec 002, BR-086 (R7, RF-9.3): a pose without a valid asset -------

    #[test]
    fn catalog_assets_list_each_texture_once() {
        // Spec 002, BR-091 (R6, RF-10.2): the preparation prewarms what the
        // catalogs can draw — every pose asset and variant asset once, and
        // every per-sprite asset once.
        let mut ps = PoseSetSubstitutor::new();
        ps.parse_toml_in(
            concat!(
                "[[pose]]\nhashes = [\"0x1\"]\nasset = \"b.png\"\n\n",
                "[[pose]]\nhashes = [\"0x2\"]\nasset = \"a.png\"\n\n",
                "[[pose.variant]]\npalette = 1\nasset = \"v.png\"\n\n",
                "[[pose]]\nhashes = [\"0x3\"]\nasset = \"b.png\"\n",
            ),
            |_| true,
        );
        assert_eq!(ps.catalog_assets(), vec!["b.png", "a.png", "v.png"]);

        let mut sub = SpriteSubstitutor::new();
        sub.parse_toml(concat!(
            "[[sub]]\nhash = \"0x00000000000000aa\"\nasset = \"z.png\"\n\n",
            "[[sub]]\nhash = \"0x00000000000000aa\"\nasset = \"p.png\"\npalette = 1\n\n",
            "[[sub]]\nhash = \"0x00000000000000bb\"\nasset = \"z.png\"\n",
        ));
        assert_eq!(sub.catalog_assets(), vec!["p.png", "z.png"]);
    }

    #[test]
    fn pose_without_asset_keeps_originals() {
        // A catalog pose with no asset, or with an asset the pack does not
        // hold, claims none of its members: their originals stay drawn. A
        // pose with its asset still applies.
        let mut ps = PoseSetSubstitutor::new();
        ps.parse_toml_in(
            concat!(
                "[[pose]]\nhashes = [\"0x1\", \"0x2\"]\nasset = \"\"\n\n",
                "[[pose]]\nhashes = [\"0x7\"]\nasset = \"graphics/missing.png\"\n\n",
                "[[pose]]\nhashes = [\"0x5\"]\nasset = \"graphics/ok.png\"\n",
            ),
            |asset| asset == "graphics/ok.png",
        );
        let occs = vec![
            occ_at(1, 100, 50),
            occ_at(2, 108, 50),
            occ_at(7, 10, 10),
            occ_at(5, 60, 60),
        ];
        let mut claimed = vec![false; occs.len()];
        let (subs, owners) = ps.resolve_with_owners(&occs, &mut claimed);
        assert_eq!(
            claimed,
            vec![false, false, false, true],
            "only the pose with its asset claims"
        );
        assert_eq!(owners[..3], [NO_OWNER; 3]);
        assert_eq!(subs.len(), 1);
        assert_eq!(subs[0].asset_path, "graphics/ok.png");
    }

    // -- Spec 002, BR-026 and BR-029 (RF-3.6): visual state sections ---------

    /// One frame of two tracked instances: instance 1 changes pose (and
    /// asset) a → b at frame 3, instance 2 stays on c.
    fn tween_frame(p: &mut TweenPlayer, f: u32) -> Vec<String> {
        p.begin_frame();
        let (target, key) = if f < 3 { ("a.png", 1) } else { ("b.png", 2) };
        vec![
            p.resolve(target, key, 100, 50),
            p.resolve("c.png", 9, 200, 50),
        ]
    }

    fn tween_player() -> TweenPlayer {
        let mut p = TweenPlayer::new();
        p.set_override(
            Some("a.png"),
            "b.png",
            vec!["ab1.png".into(), "ab2.png".into(), "ab3.png".into()],
            2,
        );
        p
    }

    #[test]
    fn tween_state_roundtrip_rf_3_6_restores_in_flight_tweens() {
        let mut linear = tween_player();
        let expected: Vec<Vec<String>> = (0..12).map(|f| tween_frame(&mut linear, f)).collect();
        assert_eq!(
            expected[4][0], "ab1.png",
            "the tween is in flight at frame 4"
        );
        assert_eq!(expected[9][0], "b.png", "and over by frame 9");

        let mut first = tween_player();
        for f in 0..5 {
            tween_frame(&mut first, f);
        }
        let saved = first.save_state();
        assert!(TweenPlayer::validate_state(&saved));
        let mut restored = tween_player();
        assert!(restored.restore_state(&saved));
        for (f, want) in expected.iter().enumerate().skip(5) {
            assert_eq!(&tween_frame(&mut restored, f as u32), want, "frame {f}");
        }
        assert_eq!(restored.save_state(), linear.save_state());

        // Control: without the state, the new player pops straight to b.png.
        let mut fresh = tween_player();
        assert_ne!(tween_frame(&mut fresh, 5)[0], expected[5][0]);
    }

    #[test]
    fn tween_state_roundtrip_rf_3_6_rejects_invalid_payloads_unchanged() {
        let mut p = tween_player();
        for f in 0..5 {
            tween_frame(&mut p, f);
        }
        let saved = p.save_state();
        let mut target = tween_player();
        tween_frame(&mut target, 0);
        let before = target.save_state();
        let mut wrong_version = saved.clone();
        wrong_version[8] ^= 1;
        // The in-flight track with its position beyond its three frames.
        let mut q = tween_player();
        for f in 0..5 {
            tween_frame(&mut q, f);
        }
        q.tracks[0].idx = 7;
        let bad_idx = q.save_state();
        for (name, payload) in [
            ("truncated", &saved[..saved.len() - 1]),
            ("version", &wrong_version[..]),
            ("idx out of range", &bad_idx[..]),
            ("empty", &[][..]),
        ] {
            assert!(!TweenPlayer::validate_state(payload), "{name}");
            assert!(!target.restore_state(payload), "{name}");
            assert_eq!(target.save_state(), before, "{name}: unchanged");
        }
    }

    /// 64 KB of VRAM where tiles 1, 2 and 3 have distinct content.
    fn grouper_vram() -> Vec<u8> {
        let mut vram = vec![0u8; 0x10000];
        for tile in 1..=3usize {
            for b in 0..32 {
                vram[tile * 32 + b] = (tile * 37 + b * 11) as u8;
            }
        }
        vram
    }

    /// Slot 5 alternates tiles 1 and 2 every three frames (an animation);
    /// slot 7 holds tile 3 (a static sprite).
    fn grouper_records(f: u32) -> Vec<u8> {
        let tile: u16 = if (f / 3).is_multiple_of(2) { 1 } else { 2 };
        let mut out = Vec::new();
        for (slot, tile, x) in [(5u8, tile, 100u16), (7u8, 3u16, 200u16)] {
            out.extend_from_slice(&(100u16 + 128).to_le_bytes());
            out.extend_from_slice(&(x + 128).to_le_bytes());
            out.extend_from_slice(&tile.to_le_bytes());
            out.extend_from_slice(&[1, 1, slot, slot]);
        }
        out
    }

    fn grouper_frame(h: &mut SpriteHasher, vram: &[u8], f: u32) -> Vec<(u64, u64)> {
        h.process_parsed_sprites(&grouper_records(f), vram);
        h.last_occurrences()
            .iter()
            .map(|o| (o.hash, o.anim_group_id))
            .collect()
    }

    #[test]
    fn animation_grouper_roundtrip_rf_3_6_restores_a_half_window() {
        let vram = grouper_vram();
        let mut linear = SpriteHasher::new();
        let expected: Vec<Vec<(u64, u64)>> = (0..64)
            .map(|f| grouper_frame(&mut linear, &vram, f))
            .collect();
        assert!(
            expected[40].iter().any(|&(_, group)| group != 0),
            "the alternating slot is grouped once the grouper recomputes"
        );

        let mut first = SpriteHasher::new();
        for f in 0..24 {
            grouper_frame(&mut first, &vram, f);
        }
        // 24 frames: one recompute done (16), the next window half full.
        let saved = first.save_animation_grouper_state();
        assert!(SpriteHasher::validate_animation_grouper_state(&saved));
        let mut restored = SpriteHasher::new();
        assert!(restored.restore_animation_grouper_state(&saved));
        for (f, want) in expected.iter().enumerate().skip(24) {
            assert_eq!(
                &grouper_frame(&mut restored, &vram, f as u32),
                want,
                "frame {f}"
            );
        }
        assert_eq!(
            restored.save_animation_grouper_state(),
            linear.save_animation_grouper_state()
        );
        let ids = |h: &SpriteHasher| h.animation_clips().iter().map(|c| c.id).collect::<Vec<_>>();
        assert_eq!(ids(&restored), ids(&linear));

        // Control: without the state the groups are lost until the next
        // recompute.
        let mut fresh = SpriteHasher::new();
        assert_ne!(grouper_frame(&mut fresh, &vram, 24), expected[24]);
    }

    #[test]
    fn animation_grouper_roundtrip_rf_3_6_rejects_invalid_payloads_unchanged() {
        let vram = grouper_vram();
        let mut h = SpriteHasher::new();
        for f in 0..24 {
            grouper_frame(&mut h, &vram, f);
        }
        let saved = h.save_animation_grouper_state();
        let before = h.save_animation_grouper_state();
        let mut bad_slot = saved.clone();
        // frame_index (8) + frame_counter (8) + slot count (4): the first slot.
        bad_slot[10 + 8 + 8 + 4] = 200;
        for (name, payload) in [
            ("truncated", &saved[..saved.len() - 1]),
            ("slot out of range", &bad_slot[..]),
            ("empty", &[][..]),
        ] {
            assert!(
                !SpriteHasher::validate_animation_grouper_state(payload),
                "{name}"
            );
            assert!(!h.restore_animation_grouper_state(payload), "{name}");
            assert_eq!(
                h.save_animation_grouper_state(),
                before,
                "{name}: unchanged"
            );
        }
    }

    fn cram_with_line0(seed: u16) -> Vec<u16> {
        (0..64u16)
            .map(|i| if i < 16 { (seed + i * 3) & 0x01FF } else { i })
            .collect()
    }

    #[test]
    fn palette_signature_roundtrip_rf_3_6_keeps_a_latched_signature() {
        // 35 stable frames latch line 0, then a 6-frame fade, then a new
        // stable palette for 35 frames.
        let script: Vec<Vec<u16>> = (0..76u16)
            .map(|f| match f {
                0..35 => cram_with_line0(10),
                35..41 => cram_with_line0(10 + (f - 34) * 5),
                _ => cram_with_line0(90),
            })
            .collect();
        let mask = 0x0006u16;
        let new_pose_sub = || {
            let mut p = PoseSetSubstitutor::new();
            p.note_sig_mask(mask);
            p
        };
        let mut linear = new_pose_sub();
        let mut expected = Vec::new();
        for words in &script {
            linear.set_cram(words);
            expected.push(linear.save_palette_signature_state());
        }

        let mut first = new_pose_sub();
        for words in &script[..38] {
            first.set_cram(words);
        }
        // Mid-fade: line 0 is unstable and keeps the signature it latched.
        let latched = first.sig_latch.get(&(0, mask)).copied();
        assert_eq!(
            latched,
            Some(palette_signature(&cram_from(&script[34]), 0, mask))
        );
        let saved = first.save_palette_signature_state();
        assert!(PoseSetSubstitutor::validate_palette_signature_state(&saved));
        let mut restored = new_pose_sub();
        assert!(restored.restore_palette_signature_state(&saved));
        for (f, words) in script.iter().enumerate().skip(38) {
            restored.set_cram(words);
            assert_eq!(
                restored.save_palette_signature_state(),
                expected[f],
                "frame {f}"
            );
        }
        assert_ne!(
            restored.sig_latch.get(&(0, mask)).copied(),
            latched,
            "the new stable palette latches its own signature"
        );

        // Control: without the state there is no signature during the fade.
        let mut fresh = new_pose_sub();
        fresh.set_cram(&script[38]);
        assert!(!fresh.sig_latch.contains_key(&(0, mask)));
    }

    fn cram_from(words: &[u16]) -> [u16; 64] {
        let mut cram = [0u16; 64];
        cram.copy_from_slice(&words[..64]);
        cram
    }

    #[test]
    fn palette_signature_roundtrip_rf_3_6_rejects_invalid_payloads_unchanged() {
        let mut p = PoseSetSubstitutor::new();
        p.note_sig_mask(0x0006);
        for _ in 0..35 {
            p.set_cram(&cram_with_line0(10));
        }
        let saved = p.save_palette_signature_state();
        let before = p.save_palette_signature_state();
        let mut bad_line = saved.clone();
        // magic+version (10) + CRAM (128) + stability (16) + count (4).
        bad_line[10 + 128 + 16 + 4] = 9;
        for (name, payload) in [
            ("truncated", &saved[..saved.len() - 1]),
            ("line out of range", &bad_line[..]),
            ("empty", &[][..]),
        ] {
            assert!(
                !PoseSetSubstitutor::validate_palette_signature_state(payload),
                "{name}"
            );
            assert!(!p.restore_palette_signature_state(payload), "{name}");
            assert_eq!(
                p.save_palette_signature_state(),
                before,
                "{name}: unchanged"
            );
        }
    }

    // -- Spec 002, BR-094 (R5, RF-9.1): the parsed list ----------------------

    /// One 10-byte parsed record: screen (x, y), attributes, size, SAT slot, chain.
    fn parsed_record(x: i16, y: i16, attr: u16, w: u8, h: u8, slot: u8, chain: u8) -> Vec<u8> {
        let mut out = Vec::new();
        out.extend_from_slice(&((y + 128) as u16).to_le_bytes());
        out.extend_from_slice(&((x + 128) as u16).to_le_bytes());
        out.extend_from_slice(&attr.to_le_bytes());
        out.extend_from_slice(&[w, h, slot, chain]);
        out
    }

    #[test]
    fn parsed_record_matches_final_sat_for_asymmetric_sprite() {
        let mut vram = vec![0u8; 65536];
        let tile_idx = 5usize;
        for (i, byte) in vram[tile_idx * VRAM_TILE_BYTES..(tile_idx + 6) * VRAM_TILE_BYTES]
            .iter_mut()
            .enumerate()
        {
            *byte = (i as u8).wrapping_mul(29).wrapping_add(7);
        }

        let attr = (1u16 << 15) | (2u16 << 13) | (1u16 << 12) | (1u16 << 11) | 5;
        let entry = SAT_BASE_H40;
        wr16(&mut vram, entry, (100i16 + SPRITE_COORD_OFFSET) as u16);
        wr16(&mut vram, entry + 2, (2u16 << 10) | (1u16 << 8));
        wr16(&mut vram, entry + 4, attr);
        wr16(&mut vram, entry + 6, (120i16 + SPRITE_COORD_OFFSET) as u16);

        let mut final_sat = SpriteHasher::new();
        final_sat.process_vram(&vram, SAT_BASE_H40);
        let final_occurrence = &final_sat.last_occurrences()[0];

        let mut parsed = SpriteHasher::new();
        parsed.process_parsed_sprites(&parsed_record(120, 100, attr, 3, 2, 0, 0), &vram);
        let parsed_occurrence = &parsed.last_occurrences()[0];

        assert_eq!(
            (
                final_occurrence.hash,
                final_occurrence.anim_group_id,
                final_occurrence.w_tiles,
                final_occurrence.h_tiles,
                final_occurrence.screen_x,
                final_occurrence.screen_y,
                final_occurrence.link,
                final_occurrence.palette,
                final_occurrence.priority,
                final_occurrence.slot,
                final_occurrence.hflip,
                final_occurrence.vflip,
            ),
            (
                parsed_occurrence.hash,
                parsed_occurrence.anim_group_id,
                parsed_occurrence.w_tiles,
                parsed_occurrence.h_tiles,
                parsed_occurrence.screen_x,
                parsed_occurrence.screen_y,
                parsed_occurrence.link,
                parsed_occurrence.palette,
                parsed_occurrence.priority,
                parsed_occurrence.slot,
                parsed_occurrence.hflip,
                parsed_occurrence.vflip,
            )
        );
    }

    #[test]
    fn parsed_list_duplicates_become_unique() {
        // The same SAT entry parsed twice (same slot, position, attributes and
        // size) is one sprite: it keeps one occurrence, at its frontmost chain
        // position. A different entry stays.
        let vram = grouper_vram();
        let mut data = parsed_record(100, 50, 1, 1, 1, 5, 3);
        data.extend(parsed_record(100, 50, 1, 1, 1, 5, 1));
        data.extend(parsed_record(140, 50, 3, 1, 1, 6, 2));
        let mut h = SpriteHasher::new();
        h.process_parsed_sprites(&data, &vram);
        let occs = h.last_occurrences();
        assert_eq!(occs.len(), 2, "the duplicate entry is one occurrence");
        let five: Vec<_> = occs.iter().filter(|o| o.slot == 5).collect();
        assert_eq!(five.len(), 1);
        assert_eq!(five[0].link, 1, "the occurrence keeps the frontmost chain");
    }

    #[test]
    fn parsed_partially_offscreen_sprite_is_an_occurrence() {
        // A sprite that crosses an edge of the screen is still drawn in part:
        // it stays an occurrence (left, top, right and bottom edges).
        let vram = grouper_vram();
        let mut data = parsed_record(-8, 50, 1, 2, 1, 0, 0);
        data.extend(parsed_record(100, -8, 1, 1, 2, 1, 1));
        data.extend(parsed_record(312, 50, 1, 2, 1, 2, 2));
        data.extend(parsed_record(100, 220, 1, 1, 2, 3, 3));
        let mut h = SpriteHasher::new();
        h.process_parsed_sprites(&data, &vram);
        assert_eq!(h.last_occurrences().len(), 4);
    }

    #[test]
    fn pose_at_the_edge_matches_from_parsed_sprites() {
        // A two-member pose crossing the left edge: both members are partially
        // visible, so both are occurrences and the pose matches (the same
        // occurrences on every frame — the edge does not make it flicker).
        let vram = grouper_vram();
        let mut data = parsed_record(-4, 60, 1, 1, 1, 0, 0);
        data.extend(parsed_record(4, 60, 3, 1, 1, 1, 1));
        let mut h = SpriteHasher::new();
        h.process_parsed_sprites(&data, &vram);
        let occs = h.last_occurrences().to_vec();
        assert_eq!(occs.len(), 2);
        let mut ps = PoseSetSubstitutor::new();
        ps.add_override(
            vec![occs[0].hash, occs[1].hash],
            Some(vec![(0, 0), (8, 0)]),
            16,
            8,
            "edge.png".into(),
        );
        let mut claimed = vec![false; occs.len()];
        let subs = ps.resolve(&occs, &mut claimed);
        assert_eq!(subs.len(), 1, "the pose at the edge matches");
        assert_eq!(claimed, vec![true, true]);
    }

    // -- Spec 002, BR-115b (RNF-1, RF-3.6): a deterministic grouper ---------

    #[test]
    fn animation_grouper_shared_hash_gets_the_same_group_in_every_instance() {
        // Hash 0x100 cycles in two slots: with 0x200 at slot 5 and with 0x300
        // at slot 7. Every instance (each HashMap has its own random seed)
        // must give it the same group: the one of the lowest slot.
        let ids: Vec<u64> = (0..10)
            .map(|_| {
                let mut g = AnimationGrouper::new();
                for f in 0..32u64 {
                    g.record(7, if f % 2 == 0 { 0x100 } else { 0x300 });
                    g.record(5, if f % 2 == 0 { 0x100 } else { 0x200 });
                    g.record(9, 0x400 + f % 3);
                }
                g.recompute();
                g.group_id_for(0x100)
            })
            .collect();
        let slot5 = {
            let mut m = [0x100u64, 0x200];
            m.sort_unstable();
            let raw: Vec<u8> = m.iter().flat_map(|h| h.to_le_bytes()).collect();
            xxh3_64(&raw)
        };
        assert!(ids.iter().all(|&id| id == ids[0]), "{ids:x?}");
        assert_eq!(ids[0], slot5, "the lowest slot's group wins");
    }
}
