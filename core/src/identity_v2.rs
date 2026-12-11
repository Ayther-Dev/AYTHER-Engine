//! Identity contract v2 functions (spec 014, M-1).
//!
//! Pure, deterministic functions for:
//! - Sprite v2 hashing (includes `w` and `h`, flip-invariant across all 4 orientations)
//! - Plane cell content v2 hashing (FNV-1a-64 over 32 pattern bytes, palette-independent)
//! - Transparency and near-transparency predicates
//! - Common quorum arithmetic

use crate::identity_kat::{AY_FNV_PRIME, AY_FNV_SEED, VRAM_TILE_BYTES};
use xxhash_rust::xxh3::xxh3_64;

const fn fnv_mix_const(h: u64, b: u8) -> u64 {
    (h ^ b as u64).wrapping_mul(AY_FNV_PRIME)
}

const fn fnv_zero_tile() -> u64 {
    let mut h = AY_FNV_SEED;
    let mut i = 0;
    while i < VRAM_TILE_BYTES {
        h = fnv_mix_const(h, 0);
        i += 1;
    }
    h
}

/// Content hash of an all-zero 32-byte tile in identity v2.
pub const TRANSPARENT_CELL_CONTENT_HASH_V2: u64 = fnv_zero_tile();

/// Expands a `w x h` Mega Drive sprite (column-major tiles, 32 bytes/tile) into
/// canonical 4-bit nibble pixels under `(h_flip, v_flip)`.
fn expand_sprite_oriented(raw: &[u8], w: u8, h: u8, h_flip: bool, v_flip: bool) -> Vec<u8> {
    let width_px = w as usize * 8;
    let height_px = h as usize * 8;
    let mut out = Vec::with_capacity(width_px * height_px);

    for py in 0..height_px {
        let sy = if v_flip { height_px - 1 - py } else { py };
        let row = sy / 8;
        let ty = sy % 8;
        for px in 0..width_px {
            let sx = if h_flip { width_px - 1 - px } else { px };
            let col = sx / 8;
            let tx = sx % 8;
            let tile_idx = col * h as usize + row;
            let off = tile_idx * VRAM_TILE_BYTES + ty * 4 + (tx >> 1);
            let byte = raw.get(off).copied().unwrap_or(0);
            let nibble = if (tx & 1) == 0 {
                (byte >> 4) & 0x0F
            } else {
                byte & 0x0F
            };
            out.push(nibble);
        }
    }
    out
}

/// Computes the v2 palette-independent sprite hash from gathered `w * h * 32`
/// pattern bytes. Includes `(w, h)` and is invariant to horizontal/vertical flip.
/// Returns `0` for invalid dimensions (`w`/`h` outside `1..=4`) or mismatched length.
pub fn sprite_pattern_hash_v2(raw: &[u8], w: u8, h: u8) -> u64 {
    if !(1..=4).contains(&w) || !(1..=4).contains(&h) {
        return 0;
    }
    let expected_len = w as usize * h as usize * VRAM_TILE_BYTES;
    if raw.len() != expected_len {
        return 0;
    }

    let mut best: Option<Vec<u8>> = None;
    for (hf, vf) in [(false, false), (true, false), (false, true), (true, true)] {
        let candidate = expand_sprite_oriented(raw, w, h, hf, vf);
        match &best {
            None => best = Some(candidate),
            Some(current) if candidate < *current => best = Some(candidate),
            _ => {}
        }
    }

    let canonical = best.unwrap_or_default();
    let mut buf = Vec::with_capacity(2 + canonical.len());
    buf.push(w);
    buf.push(h);
    buf.extend_from_slice(&canonical);
    xxh3_64(&buf)
}

/// Computes the v2 sprite hash from VRAM starting at `tile_idx` for a `w x h` sprite.
pub fn sprite_hash_v2(vram: &[u8], tile_idx: usize, w: u8, h: u8) -> u64 {
    if !(1..=4).contains(&w) || !(1..=4).contains(&h) {
        return 0;
    }
    let total = w as usize * h as usize;
    let mut raw = Vec::with_capacity(total * VRAM_TILE_BYTES);
    for t in 0..total {
        let off = (tile_idx + t) * VRAM_TILE_BYTES;
        if off + VRAM_TILE_BYTES > vram.len() {
            raw.extend_from_slice(&[0u8; VRAM_TILE_BYTES]);
        } else {
            raw.extend_from_slice(&vram[off..off + VRAM_TILE_BYTES]);
        }
    }
    sprite_pattern_hash_v2(&raw, w, h)
}

/// Computes the v2 palette-independent plane cell content hash from 32 pattern bytes.
pub fn plane_cell_content_hash_v2(pattern_bytes: &[u8; VRAM_TILE_BYTES]) -> u64 {
    let mut h = AY_FNV_SEED;
    for &b in pattern_bytes {
        h = fnv_mix_const(h, b);
    }
    h
}

/// Computes the v2 palette-independent plane cell content hash from VRAM using
/// bus word-swap (`offset ^ 1`).
pub fn plane_cell_content_hash_vram_v2(vram: &[u8], pattern: u16) -> u64 {
    let mut h = AY_FNV_SEED;
    let base = pattern as usize * VRAM_TILE_BYTES;
    for b in 0..VRAM_TILE_BYTES {
        let off = (base + b) ^ 1;
        h = fnv_mix_const(h, vram.get(off).copied().unwrap_or(0));
    }
    h
}

/// Returns `true` when every nibble in the pattern slice is `0` (R-3).
pub fn is_pattern_transparent(pattern_bytes: &[u8]) -> bool {
    pattern_bytes.iter().all(|&b| b == 0)
}

/// Returns `true` when every tile in the sprite is transparent (R-3).
pub fn is_sprite_transparent(raw_tiles: &[u8]) -> bool {
    is_pattern_transparent(raw_tiles)
}

/// Returns `true` when a plane cell is transparent: pattern `0` or all nibbles `0` (R-3).
pub fn is_cell_transparent(pattern_idx: u16, pattern_bytes: &[u8]) -> bool {
    pattern_idx == 0 || is_pattern_transparent(pattern_bytes)
}

/// Counts non-zero 4-bit pixels (opaque pixels) in `bytes`.
pub fn count_opaque_pixels(bytes: &[u8]) -> u32 {
    let mut count = 0u32;
    for &b in bytes {
        if (b & 0xF0) != 0 {
            count += 1;
        }
        if (b & 0x0F) != 0 {
            count += 1;
        }
    }
    count
}

/// Returns `true` when a member is nearly transparent: `1..=4` opaque pixels (RF-2.1).
pub fn is_nearly_transparent(bytes: &[u8]) -> bool {
    let count = count_opaque_pixels(bytes);
    count > 0 && count <= 4
}

/// Computes the minimum number of matching visible significant members required
/// by quorum (RF-4.6, RF-4.7, R-5): `ceil(threshold_pct * visible / 100)`,
/// clamped to at least `min(4, visible)` and at most `visible`.
pub fn quorum_required(visible_significant: u32, threshold_pct: u32) -> u32 {
    if visible_significant == 0 {
        return 0;
    }
    let ceil_req = (u64::from(visible_significant) * u64::from(threshold_pct)).div_ceil(100) as u32;
    let min_abs = visible_significant.min(4);
    ceil_req.max(min_abs).min(visible_significant)
}

/// Returns `true` if `matched` satisfies the quorum requirement (RF-4.6, RF-4.7, R-5).
pub fn quorum_met(matched: u32, visible_significant: u32, threshold_pct: u32) -> bool {
    visible_significant > 0 && matched >= quorum_required(visible_significant, threshold_pct)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn flip_sprite_bytes(raw: &[u8], w: u8, h: u8, h_flip: bool, v_flip: bool) -> Vec<u8> {
        let pixels = expand_sprite_oriented(raw, w, h, h_flip, v_flip);
        let width_px = w as usize * 8;
        let height_px = h as usize * 8;
        let mut out = vec![0u8; w as usize * h as usize * VRAM_TILE_BYTES];
        for col in 0..w as usize {
            for row in 0..h as usize {
                let tile_idx = col * h as usize + row;
                for ty in 0..8 {
                    let py = row * 8 + ty;
                    for tx_pair in 0..4 {
                        let px0 = col * 8 + tx_pair * 2;
                        let px1 = px0 + 1;
                        let hi = pixels[py * width_px + px0] & 0x0F;
                        let lo = pixels[py * width_px + px1] & 0x0F;
                        out[tile_idx * VRAM_TILE_BYTES + ty * 4 + tx_pair] = (hi << 4) | lo;
                    }
                }
            }
        }
        let _ = height_px;
        out
    }

    #[test]
    fn sprite_v2_distinguishes_2x2_and_4x1_and_is_flip_invariant() {
        let mut tiles = vec![0u8; 4 * VRAM_TILE_BYTES];
        for (i, b) in tiles.iter_mut().enumerate() {
            *b = ((i * 37 + 11) & 0xFF) as u8;
        }
        let h_2x2 = sprite_pattern_hash_v2(&tiles, 2, 2);
        let h_4x1 = sprite_pattern_hash_v2(&tiles, 4, 1);
        assert_ne!(h_2x2, 0);
        assert_ne!(h_2x2, h_4x1);

        for (hf, vf) in [(true, false), (false, true), (true, true)] {
            let flipped = flip_sprite_bytes(&tiles, 2, 2, hf, vf);
            assert_eq!(sprite_pattern_hash_v2(&flipped, 2, 2), h_2x2);
        }
    }

    #[test]
    fn cell_content_v2_is_palette_independent() {
        let vram: Vec<u8> = (0..4096).map(|i| ((i * 37 + 11) & 0xFF) as u8).collect();
        let h_vram = plane_cell_content_hash_vram_v2(&vram, 1);
        let mut unswapped = [0u8; VRAM_TILE_BYTES];
        for b in 0..VRAM_TILE_BYTES {
            unswapped[b] = vram[(32 + b) ^ 1];
        }
        assert_eq!(h_vram, plane_cell_content_hash_v2(&unswapped));
    }

    #[test]
    fn transparency_and_near_transparency_cases() {
        let zero_tile = [0u8; VRAM_TILE_BYTES];
        assert!(is_pattern_transparent(&zero_tile));
        assert!(is_cell_transparent(0, &[0x11; VRAM_TILE_BYTES]));
        assert!(is_cell_transparent(5, &zero_tile));
        assert!(!is_cell_transparent(5, &[0x10; VRAM_TILE_BYTES]));
        assert!(is_sprite_transparent(&[0u8; 4 * VRAM_TILE_BYTES]));
        assert_eq!(
            plane_cell_content_hash_v2(&zero_tile),
            TRANSPARENT_CELL_CONTENT_HASH_V2
        );

        let mut four_opaque = [0u8; VRAM_TILE_BYTES];
        four_opaque[0] = 0x12; // 2 opaque pixels
        four_opaque[1] = 0x34; // 2 opaque pixels -> 4 total
        assert_eq!(count_opaque_pixels(&four_opaque), 4);
        assert!(is_nearly_transparent(&four_opaque));

        let mut five_opaque = four_opaque;
        five_opaque[2] = 0x50; // +1 opaque pixel -> 5 total
        assert_eq!(count_opaque_pixels(&five_opaque), 5);
        assert!(!is_nearly_transparent(&five_opaque));
        assert!(!is_nearly_transparent(&zero_tile));
    }

    #[test]
    fn quorum_e3_rows_and_boundaries() {
        // E-3 rows:
        assert_eq!(quorum_required(7, 90), 7);
        assert_eq!(quorum_required(10, 50), 5);
        assert_eq!(quorum_required(4, 75), 4);
        assert_eq!(quorum_required(3, 50), 3);
        assert_eq!(quorum_required(3, 90), 3);
        // Boundaries:
        assert_eq!(quorum_required(0, 90), 0);
        assert!(!quorum_met(0, 0, 90));
        assert_eq!(quorum_required(10, 100), 10);
        assert!(quorum_met(10, 10, 100));
        assert!(!quorum_met(9, 10, 100));
        assert!(quorum_met(5, 10, 50));
        assert!(!quorum_met(4, 10, 50));
    }

    #[test]
    fn property_1000_cases_flip_invariant_and_palette_independent() {
        // Fixed-seed xorshift64* PRNG
        let mut state: u64 = 0x9E37_79B9_7F4A_7C15;
        let mut next_u64 = || -> u64 {
            state ^= state >> 12;
            state ^= state << 25;
            state ^= state >> 27;
            state.wrapping_mul(0x2545_F491_4F6C_DD1D)
        };

        for _ in 0..1000 {
            let w = ((next_u64() % 4) + 1) as u8;
            let h = ((next_u64() % 4) + 1) as u8;
            let len = w as usize * h as usize * VRAM_TILE_BYTES;
            let mut raw = vec![0u8; len];
            for chunk in raw.chunks_mut(8) {
                let r = next_u64().to_le_bytes();
                let take = chunk.len();
                chunk.copy_from_slice(&r[..take]);
            }
            let base_hash = sprite_pattern_hash_v2(&raw, w, h);
            let hf = (next_u64() & 1) != 0;
            let vf = (next_u64() & 1) != 0;
            let flipped = flip_sprite_bytes(&raw, w, h, hf, vf);
            assert_eq!(sprite_pattern_hash_v2(&flipped, w, h), base_hash);

            // Cell content v2 depends only on pattern bytes (independent of palette 0..3)
            let mut pat = [0u8; VRAM_TILE_BYTES];
            pat.copy_from_slice(&raw[..VRAM_TILE_BYTES]);
            let c0 = plane_cell_content_hash_v2(&pat);
            let mut vram = vec![0u8; 64];
            for b in 0..VRAM_TILE_BYTES {
                vram[b ^ 1] = pat[b];
            }
            assert_eq!(plane_cell_content_hash_vram_v2(&vram, 0), c0);
        }
    }
}
