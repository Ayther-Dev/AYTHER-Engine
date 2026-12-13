#include "session/frame_observation.h"

#include "ayther_core_ffi.h"
#include "libretro_host/ayther_api.h"
#include "session/parsed_sprite_join.h"
#include "session/plane_bands.h"
#include "session/sprite_line_limits.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace ayther::session {

namespace {

constexpr int kTileBytes = 32;
constexpr std::array<std::uint8_t, kTileBytes> kZeroTile{};

std::span<const std::uint8_t> tile_slice(std::span<const std::uint8_t> vram,
                                         std::uint16_t pattern) noexcept {
  const std::size_t offset = static_cast<std::size_t>(pattern) * kTileBytes;
  if (offset + kTileBytes > vram.size()) {
    return kZeroTile;
  }
  return vram.subspan(offset, kTileBytes);
}

} // namespace

void TileHashCacheV2::begin_frame() noexcept {
  if (++generation_ == 0) {
    // Wrapped: forget every check rather than trust a stale generation.
    for (Slot &slot : slots_) {
      slot.checked_generation = 0;
    }
    generation_ = 1;
  }
}

TileHashCacheV2::Value
TileHashCacheV2::lookup(std::uint16_t pattern,
                        std::span<const std::uint8_t> tile) {
  if (pattern >= kPatterns ||
      tile.size() != static_cast<std::size_t>(kTileBytes)) {
    ++recomputed_;
    return Value{ayther_plane_cell_content_hash_v2(tile.data()),
                 ayther_is_pattern_transparent(tile.data())};
  }
  Slot &slot = slots_[pattern];
  if (slot.valid && slot.checked_generation == generation_) {
    return slot.value;
  }
  if (!slot.valid ||
      std::memcmp(slot.bytes.data(), tile.data(), kTileBytes) != 0) {
    std::memcpy(slot.bytes.data(), tile.data(), kTileBytes);
    slot.value = Value{ayther_plane_cell_content_hash_v2(tile.data()),
                       ayther_is_pattern_transparent(tile.data())};
    slot.valid = true;
    ++recomputed_;
  }
  slot.checked_generation = generation_;
  return slot.value;
}

VideoMode compute_video_mode(std::span<const std::uint8_t> regs) {
  VideoMode mode{};
  if (regs.size() < 0x20) {
    return mode;
  }
  mode.h40 = (regs[0x0C] & 0x01U) != 0;
  const bool v30 = (regs[0x01] & 0x08U) != 0;
  mode.active_width = mode.h40 ? 320 : 256;
  mode.active_height = v30 ? 240 : 224;
  mode.total_lines = mode.active_height;
  return mode;
}

WindowRect compute_window_rect(std::span<const std::uint8_t> regs,
                               const VideoMode &mode) {
  if (regs.size() < 0x20) {
    return {};
  }
  const int vbound = static_cast<int>(regs[0x12] & 0x1FU);
  const bool vdown = ((regs[0x12] >> 7U) & 1U) != 0;
  const int hbound = static_cast<int>(regs[0x11] & 0x1FU) * 2;
  const bool hright = ((regs[0x11] >> 7U) & 1U) != 0;

  const int win_y0 = vdown ? (std::min)(vbound * 8, mode.active_height) : 0;
  const int win_y1 =
      vdown ? mode.active_height : (std::min)(vbound * 8, mode.active_height);
  const bool has_v = win_y1 > win_y0;

  const int win_x0 = hright ? (std::min)(hbound * 8, mode.active_width) : 0;
  const int win_x1 =
      hright ? mode.active_width : (std::min)(hbound * 8, mode.active_width);
  const bool has_h = win_x1 > win_x0;

  if (!has_v && !has_h) {
    return {};
  }
  if (has_v && !has_h) {
    return WindowRect{0, win_y0, mode.active_width, win_y1 - win_y0};
  }
  if (has_h && !has_v) {
    return WindowRect{win_x0, 0, win_x1 - win_x0, mode.active_height};
  }
  if ((win_y1 - win_y0) >= mode.active_height ||
      (win_x1 - win_x0) >= mode.active_width) {
    return WindowRect{0, 0, mode.active_width, mode.active_height};
  }
  return WindowRect{win_x0, win_y0, win_x1 - win_x0, win_y1 - win_y0};
}

std::vector<ObservedCellV2>
build_plane_cells_v2(std::span<const std::uint8_t> vram,
                     std::span<const std::uint8_t> vsram,
                     std::span<const std::uint8_t> regs, const VideoMode &mode,
                     const WindowRect &window, TileHashCacheV2 *cache) {
  std::vector<ObservedCellV2> out;
  if (cache != nullptr) {
    cache->begin_frame();
  }
  if (regs.size() < 0x20 || vram.empty()) {
    return out;
  }

  using namespace plane_bands_detail;
  PlaneBandInput in{};
  in.vram = vram;
  in.regs = regs;
  in.vsram = vsram;
  in.width = mode.active_width;
  in.height = mode.active_height;

  const int wc = plane_cells(regs[0x10] & 3);
  const int hc = plane_cells((regs[0x10] >> 4) & 3);

  struct ColumnRun {
    int lo = 0;
    int hi = 0;
    int v = 0;
  };

  for (int plane = 0; plane < 2; ++plane) {
    const std::uint32_t base =
        plane == 0 ? (static_cast<std::uint32_t>(regs[0x02] & 0x38U) << 10U)
                   : (static_cast<std::uint32_t>(regs[0x04] & 0x07U) << 13U);

    std::vector<ColumnRun> col_runs;
    for (int col = 0; col * 16 < mode.active_width; ++col) {
      const int v = plane_vscroll(in, plane, col);
      const int x1 = (std::min)(col * 16 + 16, mode.active_width);
      if (!col_runs.empty() && col_runs.back().v == v) {
        col_runs.back().hi = x1;
      } else {
        col_runs.push_back(ColumnRun{col * 16, x1, v});
      }
    }

    for (const ColumnRun &c : col_runs) {
      const int v = c.v;
      const int row_lo = floor_div(v, 8);
      const int row_hi = floor_div(mode.active_height - 1 + v, 8);

      for (int row = row_lo; row <= row_hi; ++row) {
        const int screen_y = row * 8 - v;
        const int first_line = (std::max)(0, screen_y);
        const int last_line = (std::min)(mode.active_height - 1, screen_y + 7);
        if (first_line > last_line) {
          continue;
        }

        const int h = plane_hscroll(in, plane, first_line);
        bool deformed = false;
        for (int line = first_line + 1; line <= last_line; ++line) {
          if (plane_hscroll(in, plane, line) != h) {
            deformed = true;
            break;
          }
        }

        const int cell_lo = floor_div(c.lo - h, 8);
        const int cell_hi = floor_div(c.hi - 1 - h, 8);
        const int py = wrap(row, hc);

        for (int cell = cell_lo; cell <= cell_hi; ++cell) {
          const int px = wrap(cell, wc);
          const std::uint32_t addr =
              base + static_cast<std::uint32_t>(py * wc + px) * 2U;
          const std::uint32_t w = le16(vram, addr);
          const std::uint16_t pattern = static_cast<std::uint16_t>(w & 0x7FFU);
          const auto tile = tile_slice(vram, pattern);

          ObservedCellV2 obs{};
          TileHashCacheV2::Value tv{};
          if (cache != nullptr) {
            tv = cache->lookup(pattern, tile);
          } else {
            tv.content_hash = ayther_plane_cell_content_hash_v2(tile.data());
            tv.transparent = ayther_is_pattern_transparent(tile.data());
          }
          obs.content_hash = tv.content_hash;
          obs.pattern = pattern;
          obs.plane = static_cast<std::uint8_t>(plane);
          obs.palette = static_cast<std::uint8_t>((w >> 13U) & 3U);
          obs.h_flip = ((w >> 11U) & 1U) != 0;
          obs.v_flip = ((w >> 12U) & 1U) != 0;
          obs.priority = ((w >> 15U) & 1U) != 0;
          obs.plane_x = px;
          obs.plane_y = py;
          obs.screen_x = cell * 8 + h;
          obs.screen_y = screen_y;
          obs.deformed = deformed;
          obs.transparent = (pattern == 0) || tv.transparent;

          if (obs.transparent) {
            obs.visible = false;
            obs.visibility_reason = CellVisibilityReason::Transparent;
          } else if (!is_cell_in_active_area(obs.screen_x, obs.screen_y,
                                             mode)) {
            obs.visible = false;
            obs.visibility_reason = CellVisibilityReason::OffScreen;
          } else if (plane == 0 &&
                     window.overlaps(obs.screen_x, obs.screen_y, 8, 8)) {
            obs.visible = false;
            obs.visibility_reason = CellVisibilityReason::Window;
          } else {
            obs.visible = true;
            obs.visibility_reason = CellVisibilityReason::Visible;
          }
          out.push_back(obs);
        }
      }
    }
  }

  return out;
}

SpriteExcuseReason
excuse_reason_from_outcome(std::uint8_t outcome_flags) noexcept {
  if ((outcome_flags & AYTHER_SPR_OUT_DRAWN) != 0) {
    return SpriteExcuseReason::None;
  }
  if ((outcome_flags & AYTHER_SPR_OUT_DROP_LINE) != 0) {
    return SpriteExcuseReason::DropLine;
  }
  if ((outcome_flags & AYTHER_SPR_OUT_DROP_PIXEL) != 0) {
    return SpriteExcuseReason::DropPixel;
  }
  if ((outcome_flags & AYTHER_SPR_OUT_MASKED_X0) != 0) {
    return SpriteExcuseReason::MaskedX0;
  }
  return SpriteExcuseReason::None;
}

std::vector<ObservedSpriteV2>
build_observed_sprites_v2(std::span<const std::uint8_t> parsed_sprites_le,
                          std::span<const std::uint8_t> vram,
                          const VideoMode &mode, bool sprite_outcome_available,
                          std::span<const std::uint8_t> sprite_outcome_slots) {
  const std::size_t count = parsed_sprites_le.size() / kParsedSpriteRecordSize;
  std::vector<ObservedSpriteV2> out;
  if (count == 0) {
    return out;
  }

  std::vector<ParsedSprite> parsed;
  parsed.reserve(count);
  out.reserve(count);

  std::vector<std::uint8_t> scratch_tiles;
  for (std::size_t i = 0; i < count; ++i) {
    const auto rec = parsed_sprites_le.subspan(i * kParsedSpriteRecordSize,
                                               kParsedSpriteRecordSize);
    const std::uint16_t yr = static_cast<std::uint16_t>(rec[0]) |
                             (static_cast<std::uint16_t>(rec[1]) << 8U);
    const std::uint16_t xr = static_cast<std::uint16_t>(rec[2]) |
                             (static_cast<std::uint16_t>(rec[3]) << 8U);
    const std::uint16_t attr = static_cast<std::uint16_t>(rec[4]) |
                               (static_cast<std::uint16_t>(rec[5]) << 8U);
    const std::uint8_t w_tiles = std::clamp<std::uint8_t>(rec[6], 1, 4);
    const std::uint8_t h_tiles = std::clamp<std::uint8_t>(rec[7], 1, 4);
    const std::uint8_t slot = rec[8];
    const std::uint8_t chain_pos = rec[9];

    const std::uint16_t pattern = static_cast<std::uint16_t>(attr & 0x7FFU);
    const std::size_t tile_count = static_cast<std::size_t>(w_tiles) * h_tiles;
    const std::size_t byte_count = tile_count * kTileBytes;
    const std::size_t vram_offset =
        static_cast<std::size_t>(pattern) * kTileBytes;

    const std::uint8_t *tile_ptr = nullptr;
    if (vram_offset + byte_count <= vram.size()) {
      tile_ptr = vram.data() + vram_offset;
    } else {
      scratch_tiles.assign(byte_count, 0);
      if (vram_offset < vram.size()) {
        const std::size_t avail = vram.size() - vram_offset;
        std::copy_n(vram.data() + vram_offset, avail, scratch_tiles.data());
      }
      tile_ptr = scratch_tiles.data();
    }

    ObservedSpriteV2 obs{};
    obs.content_hash = ayther_sprite_pattern_hash_v2(
        tile_ptr, static_cast<std::uint32_t>(byte_count), w_tiles, h_tiles);
    obs.slot = slot;
    obs.chain_pos = chain_pos;
    obs.width_tiles = w_tiles;
    obs.height_tiles = h_tiles;
    obs.palette = static_cast<std::uint8_t>((attr >> 13U) & 3U);
    obs.h_flip = (attr & 0x0800U) != 0;
    obs.v_flip = (attr & 0x1000U) != 0;
    obs.screen_x = static_cast<int>(xr) - 128;
    obs.screen_y = static_cast<int>(yr) - 128;
    obs.transparent = ayther_is_sprite_transparent(
        tile_ptr, static_cast<std::uint32_t>(byte_count));

    if (sprite_outcome_available && slot < sprite_outcome_slots.size()) {
      obs.has_outcome = true;
      obs.outcome_flags = sprite_outcome_slots[slot];
      obs.excuse_reason = excuse_reason_from_outcome(obs.outcome_flags);
      obs.excused = (obs.excuse_reason != SpriteExcuseReason::None);
    }

    ParsedSprite ps{};
    ps.x_raw = static_cast<std::int16_t>(xr);
    ps.y = static_cast<std::int16_t>(obs.screen_y);
    ps.w_tiles = w_tiles;
    ps.h_tiles = h_tiles;
    ps.chain = chain_pos;
    parsed.push_back(ps);
    out.push_back(obs);
  }

  const auto limits =
      line_limits_for(static_cast<std::uint32_t>(mode.active_width), false);
  const auto rows = drawn_rows(parsed, mode.total_lines, limits);
  for (std::size_t i = 0; i < count; ++i) {
    out[i].drawn = rows[i].drawn();
    out[i].drawn_y0 = rows[i].y0;
    out[i].drawn_y1 = rows[i].y1;
    out[i].partial_line_drop = rows[i].partial(parsed[i], mode.total_lines);
  }

  return out;
}

} // namespace ayther::session
