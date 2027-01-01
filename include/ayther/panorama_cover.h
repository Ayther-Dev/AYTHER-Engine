#pragma once
// ---------------------------------------------------------------------------
// panorama_cover.h — the COVERAGE rule of a Panorama.
//
// "Is what is seen at this position the strip, or is it something else drawn on
// top of the same plane?" Once the camera has anchored, that has to be answered
// cell by cell, and `FrameView.panorama_cover` comes out of that count.
//
// IT LIVES IN A HEADER AND NOT INSIDE THE SESSION because it is a rule of the
// strip FORMAT —like `ayther_plane_tile_hash_variants`, which it leans on— and
// because the defect it fixes could not be tested without a ROM and a
// twenty-minute capture. Here it is tested with three made-up hashes.
//
// THE DEFECT (measured on Sonic 3 & Knuckles f2092). One position of the strip
// can have SEVERAL hashes: an animated cell has one per state, and a scroll
// that crossed into another zone stacks two sections of the level at the same
// position. The index keeps them all —every state has to be able to ANCHOR—
// but the PNG keeps ONE (`Cell::last` in the stitcher).
//
// Accepting any of them to verify coverage declares "anchored, 100 % coverage"
// over a strip that shows a different section of the level: the exported crop
// was Angel Island —sky, water, grass— while the frame was a cave.
//
// WHY IT IS ALMOST NEVER SEEN: the native area corrects itself, because the
// live cells the strip did not claim are drawn on top and hide the weak anchor.
// What exposes it is widescreen (EM-8.1), where the extended area has nothing
// to correct itself with — there you see exactly what the strip holds.
//
// WHAT THE FIX IS NOT: a coverage floor. Both available numbers were tried and
// neither separates the cases (Golden Axe extends WELL at 69 %; Sonic 3 & K
// extends BADLY at 100 %). A threshold tuned against two data points is a
// fragile patch dressed up as a fix.
//
// THE FIX is to align the index with the drawing: coverage is verified against
// the hash the strip KEEPS and not against any of the ones that passed through
// there. The others are not discarded — they stay in the anchoring index, where
// multiplicity helps vote on where the camera is and one extra vote is offset
// by the other thirty. What they may not do is decide WHAT IS DRAWN where
// nobody is going to correct it.
// ---------------------------------------------------------------------------
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ayther {

/// The 4 readings of `h` under palette line `pal`, with `out[0]` = `h` as-is.
/// The real implementation lives in the core (exact arithmetic: the PRIME is
/// invertible mod 2⁶⁴); this is only the function type, so it can be injected
/// into the test without dragging in the core.
using PanoHashVariantsFn = void (*)(uint64_t h, uint8_t pal, uint64_t out[4]);

/// Is the cell the STRIP DRAWS at this position the observed one?
///
/// `strip` holds the hashes of the strip at that position, **with the drawn one
/// first** — the order is guaranteed by `AytherSession::bg_cells`, and for a
/// baked pack, by the TOML that came out of it.
///
/// An empty strip at that position does **not** match: there is nothing to
/// compare against, and "I do not know" is not "yes". That is the difference
/// between not covering a cell and asserting that the strip explains it.
inline bool panorama_pos_matches(const std::vector<uint64_t> &strip, uint64_t h,
                                 uint8_t pal, PanoHashVariantsFn variants) {
  if (strip.empty())
    return false;
  // The DIRECT path first: with no repaletting —the normal case— this costs
  // nothing, and the extra work is paid only by cells that were going to be
  // discarded anyway.
  const uint64_t rendered_hash = strip[0];
  if (rendered_hash == h)
    return true;
  // The same drawing under another CRAM line produces a different hash (the
  // line enters at the end of the FNV). The four readings are exact, not
  // approximate.
  uint64_t var[4];
  variants(h, pal, var);
  for (int i = 1; i < 4; ++i)
    if (rendered_hash == var[i])
      return true;
  return false;
}

/// Is this cell in the MARGIN the author declared under the strip?
///
/// The strip knows what the game showed while it was captured; a screen shake
/// uncovers rows it never saw. The HD image may have art for them (`margin_px`
/// native pixels under the rectangle), and there is nothing to compare there:
/// the author's declaration is what says the image covers them.
///
/// A cell counts only if the image covers all of it that is on screen: one
/// whose visible part goes past the margin keeps its original, instead of
/// leaving a hole.
inline bool panorama_margin_covers(int32_t lx, int32_t ly, int32_t origin_x,
                                   int32_t origin_y, uint16_t w_cells,
                                   uint16_t h_cells, uint16_t margin_px,
                                   int32_t cam_y, int32_t screen_h) {
  if (margin_px == 0 || w_cells == 0 || h_cells == 0)
    return false;
  if (lx < origin_x || lx >= origin_x + int32_t{w_cells})
    return false;
  if (ly < origin_y + int32_t{h_cells})
    return false;
  const int32_t cell_end = (ly + 1) * 8;
  const int32_t screen_end = cam_y + screen_h;
  const int32_t seen_end = cell_end < screen_end ? cell_end : screen_end;
  return seen_end <= (origin_y + int32_t{h_cells}) * 8 + int32_t{margin_px};
}

/// The NORMAL LIGHT of a panorama: how lit its scenes are when nothing fades.
///
/// A fade or a flash is measured against it. Without it the Engine takes the
/// brightest frame it has seen so far as normal, so the first fade-in of a
/// scene shows the HD strip at full brightness, and a flash raises the bar for
/// good.
///
/// A game may hold the same strip under several palettes (day, sunset). Each
/// one is normal, and the art is shown as drawn in all of them: what counts is
/// how far the live palette is from the one it looks like.
struct PanoramaLight {
  /// A palette line as the game holds it: per channel, the SUM of the 3-bit
  /// levels of colours 1-15 (0..105). Sums, so a normal frame gives exactly 1.
  struct Scene {
    uint8_t line = 0;
    uint8_t rgb[3] = {0, 0, 0};
    bool operator==(const Scene &) const = default;
  };
  /// Cells of the strip that use each CRAM line: the weight of that line.
  uint32_t cells[4] = {0, 0, 0, 0};
  std::vector<Scene> scenes;

  [[nodiscard]] bool valid() const noexcept {
    for (const Scene &s : scenes)
      if (cells[s.line & 3] && (s.rgb[0] | s.rgb[1] | s.rgb[2]))
        return true;
    return false;
  }
  bool operator==(const PanoramaLight &) const = default;
};

/// Most scenes a panorama declares; a reader drops the rest.
inline constexpr size_t kPanoramaMaxScenes = 16;
/// Largest gain of the strip's tint (the byte is Q2.6, so 255/64 would fit).
inline constexpr double kPanoramaTintMax = 2.0;

inline double panorama_luma(double r, double g, double b) noexcept {
  return 0.299 * r + 0.587 * g + 0.114 * b;
}

/// The tint of the strip (Q2.6, 64 = as drawn) for the live palettes. `live` is
/// the mean of colours 1-15 per line and channel, 0..1.
///
/// Each line is compared with the scene of its own HUE (a fade keeps the hue),
/// and only the brightness moves the strip: multiplying the art by a colour
/// ratio does not turn a day into a sunset.
inline uint8_t panorama_light_tint(const PanoramaLight &ref,
                                   const double (&live)[4][3]) noexcept {
  double have = 0.0, want = 0.0;
  for (uint8_t line = 0; line < 4; ++line) {
    if (!ref.cells[line])
      continue;
    const double *l = live[line];
    double best = -1.0, best_luma = 0.0;
    for (const PanoramaLight::Scene &s : ref.scenes) {
      const double n2 = double(s.rgb[0]) * s.rgb[0] +
                        double(s.rgb[1]) * s.rgb[1] +
                        double(s.rgb[2]) * s.rgb[2];
      if (s.line != line || n2 <= 0.0)
        continue;
      const double dot = l[0] * s.rgb[0] + l[1] * s.rgb[1] + l[2] * s.rgb[2];
      const double likeness = dot * dot / n2; // the square of |live|·cos
      if (likeness > best) {
        best = likeness;
        best_luma = panorama_luma(s.rgb[0], s.rgb[1], s.rgb[2]) / 105.0;
      }
    }
    have += ref.cells[line] * panorama_luma(l[0], l[1], l[2]);
    want += ref.cells[line] * best_luma;
  }
  double f = want > 0.0 ? have / want : 1.0;
  f = f < 0.0 ? 0.0 : (f > kPanoramaTintMax ? kPanoramaTintMax : f);
  return static_cast<uint8_t>(f * 64.0 + 0.5);
}

} // namespace ayther
